# The crowd's input: movement records, snapshots, or both (#1928)

**Both, through one stream. Build the stream with poses first, because every game can use them and they
already remove the matrices from the CPU. Add movement records second, because they stop KESTREL's CPU cost
from growing with the number of guests. Before either, land three changes to the submission that need no new
input and remove more milliseconds than the input itself.**

Design for [#1928](https://github.com/drsnuggles8/OloEngineBase/issues/1928), written 2026-12-22 against
master 585b0ede2. The stream itself is not built. The counter that tests its main assumption is written but has not
been compiled or run ([The counter](#the-counter)). Numbers marked *estimate* are calculated, not measured.

**State on 2026-12-23.** Of [the order of small pull requests](#the-order-of-small-pull-requests), 1 is #2167 (on master since 24 December), and 2 and 3
are written on this branch together with [the shared pose store](crowd-clip-store-1748.md): one upload, one dispatch
and one set of lists per body, with the clip as data of the member. None of it has been compiled or measured. "Today" below is
the code before both.

Design context: engine-only, presentation. Constrained by
[G-17](../../OloEditor/KestrelProject/docs/gameplay/guests-and-networks.md#g-17) (rendering never changes the
simulation), [AUD-21](../../OloEditor/KestrelProject/docs/gameplay/guests-and-networks.md#aud-21) (20,000
guests at least, never reduced to meet a budget) and constitution principle 5.

## What happens today

Per displayed frame, for each of the 21,313 guests of the busy world:

1. `LiftVisuals::Present` moves the carriers and computes a transform for every rider from its carrier's grip.
2. `GuestCrowd::Refresh` lists every queue and line and sorts the riders by ID.
3. `GuestCrowd::BuildMembers` calls `MapGuest` (find the run, evaluate position, turn and clip) and packs a
   272-byte `InstanceData` with three matrices.
4. `Scene` hands the members to `CrowdRenderer::Submit`, once per body model. `GPUSceneCrowdRange::Commit`
   copies them again, inverts every transform for the normal matrix and supplies the previous transform. Nobody
   uses the normal and previous matrices of step 3.
5. `Submit` copies the members into groups, one per animation clip. For every group **and every body part**,
   `CrowdCull::Dispatch` uploads the group and runs one compute cull. A skier has ten parts.
6. `ExtractGPUSceneCrowdPart` writes one GPU Scene record per guest and part for ray tracing.
7. Since #2104 one shadow caster per group culls on the GPU from the first part's uploaded members.

Four facts in this path decide the order of work.

| Fact | Evidence |
|---|---|
| **The members are uploaded ten times a frame**, once per body part, with the same bytes | `CrowdRenderer.cpp:514`, `CrowdCull.cpp:221`. 21,313 × 10 × 272 B = 57,971,360 B, exactly the `crowdInputBytes` the [Radeon capture](kestrel-busy-view-profile.md) reports |
| **The per-part ray records have no reader in KESTREL's configuration.** Only ray tracing reads the instance table. OpenGL has none, and the hybrid passes run on Deferred only (`HybridProducersWanted`). The path tracer is off. The game and the benchmark use Forward | `RayTracingScene::Update` returns early without a device. `RayTracingScenePass::IsEnabled` has no consumer test, so Vulkan Forward builds a TLAS of 213,130 instances that nothing traces |
| **A clip change moves a guest to another batch.** A skier's turn clip changes every few metres | Up to 10 clips × 3 bodies × 10 parts = 300 dispatches and 900 indirect draws per view. The GPU cannot choose a clip while the CPU must group by it |
| **Picking knows the crowd, not the guest.** All guests of a body write the owner's entity ID | `PBR_MultiLight.glsl:1084`, `GPUSceneCrowdRange::Commit` |

After #2134 the ray records still cost the following in the close view (self times from
[#2134](https://github.com/drsnuggles8/OloEngineBase/pull/2134), RTX 4090). Zone sums can overstate a saving.

| Close, ms | Commit | Extract | Remove | Upload | Walk | TLAS | Sum | Frame p50 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| OpenGL | 9.2 | 3.5 | 3.0 | 2.9 | - | - | **18.7** | 66.1 |
| Vulkan | 9.6 | 3.7 | 3.0 | 13.1 | 13.2 | 5.5 | **48.1** | 101.4 |

Without guests the same view takes 18.4 ms (OpenGL) and 19.0 ms (Vulkan) in a separate campaign. So about
40 % of the crowd's cost on OpenGL, and more than half on Vulkan, is work nobody reads. The mapping
(steps 2 and 3) took 5.6 ms on 14 December and is the only part the choice of input changes directly.

## The two inputs compared

**A pose per tick does not work for KESTREL.** The issue proposes to interpolate between the two latest
simulation snapshots. A KESTREL tick is 60 simulated seconds. A skier covers about 250 m in it and makes 10
to 20 turns. A straight line between two ticks cuts through the forest and shows no turn. So for KESTREL a
snapshot means a pose per guest **per displayed frame**, computed on the CPU as today. Interpolation between
snapshots stays in the stream for games whose tick is a fraction of a second.

| | A: pose per guest per frame | B: movement record per started activity |
|---|---|---|
| CPU per frame | every guest: find its run, evaluate, turn, clip | the guests who started something since the last tick, plus a scan of the guests on tick frames |
| Upload per frame at 21,313 guests | 1.36 MB (12.8 MB at 200,000) | *estimate* 0.17 MB on a tick frame, none between ticks |
| At speed 1, 60 frames a second | 60 full mappings a second | one tick a second, so 59 of 60 frames map only the riders leaving a lift |
| At speed 4, one tick a frame | the same | every frame maps the changed guests |
| Where the look lives | C++ in the game | a shader, with a CPU copy that must agree |
| General | yes | yes, but only games with long activities on fixed paths gain |
| New risk | low: only the matrices move to the GPU | the shader and the CPU copy can drift; curves must be resident |
| Enough for 20,000 guests? | *estimate* yes: 5.6 ms spread over the worker threads fits the 3 ms crowd allocation | yes |
| Enough for 100,000 to 200,000? | no, the mapping alone would take 26 to 53 ms of CPU | yes for the frames; the scan needs a change list |

B does not replace A. A rider gliding off a chair depends on contact roll, FIFO holds and a landing height
that `LiftVisuals` keeps between frames. That stays on the CPU and arrives as poses, 1 to 2 % of the riders.

## The counter

`GuestRecordRate` in [GuestRecordRateTest.cpp](../../OloEditor/KestrelProject/Source/Tests/GuestRecordRateTest.cpp)
runs the benchmark's busy world for the same two simulated hours at speeds 1 to 5 and compares every guest
with the frame before. It reports, by activity, the changed records per simulated second, per real second and
per frame (mean, p95, most), and the guests who only moved up in a queue. The 1k rung runs in CI and checks
the counts against the simulation's own counters. The 20,000-guest run is opt-in:

```powershell
$env:OLO_KESTREL_GUEST_RECORD_RATE = 1
build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=GuestRecordRate.*
```

A guest's own record does not change when it boards. The lift moves it from the queue to the line. The
counter counts that as a change, because the movement on screen changes.

**Prediction (estimate), to be compared with the result.** At 11:30, 5,882 guests ski, 12,228 queue and 3,203
ride. The fixture's rides take 204 to 406 s, so 8 to 16 guests board per simulated second, and as many join a
queue. Two to three runs follow a ride, so 16 to 45 runs start. Together that is **30 to 80 changes per
simulated second**, 2,000 to 5,000 per tick, or 9 to 23 % of the guests.

| If the counter says | Then |
|---|---|
| up to 25 % of the guests change per tick, as predicted | build both; B saves at least three quarters of the mapping at speed 4 and nearly all of it at speeds 1 to 3 |
| 25 to 50 % | build B for runs and rides only if the poses, mapped on the workers, miss the 3 ms crowd allocation on the Radeon host |
| above 50 % | stop after A; B's shader copy is not worth its risk, and #1928 keeps its effort of 5 |
| most changes are runs shorter than a tick (the 30 and 60 s connectors) | keep connectors as poses, or draw a guest's whole way as one record |
| queue moves per tick far above the other changes (expected: most of the 12,228) | confirms the queue table below; a record that stores its place would rewrite half the crowd per tick |
| speed 5 changes more than half the guests per frame | nothing: a frame then spans six minutes, and no input makes that motion readable |

The counter does not see the boardings `LiftVisuals` projects between two ticks. They add changes to frames
without a tick but none to the total.

## The stream

An engine type, `CrowdStream`, one per crowd owner. The game writes records into stable slots. The renderer
uploads only dirty ranges and builds the members on the GPU, once per physical frame, before any view culls.
The placement path (`InstancedMeshComponent`) stays for authored crowds.

### The record

One size for every kind, 64 bytes, std430. The issue asks for 32 to 48 bytes. A path needs the extra 16 for
its turns, and one size keeps slots, dirty ranges and uploads simple.

| Offset | Field | Meaning |
|---:|---|---|
| 0 | `uvec2 StableID` | the guest's serial |
| 8 | `uint` kind (4 bits), flags (4), clip set (8), phase offset (16) | what moves it, and what it plays |
| 12 | `uint Source` | index of a curve, a queue or a frame |
| 16 | `uint Start` | whole simulated second, exact for 136 years |
| 20 | `float Duration` | seconds |
| 24 | `float From, To` | metres along the curve |
| 32 | `vec4 Place` | by kind: position and yaw; lane; queue ticket; seat offset |
| 48 | `vec4 Turn` | path: weave amplitude, 1 / wavelength, phase, turn threshold. Move: end position and yaw |

| Kind | Position comes from | KESTREL uses it for |
|---|---|---|
| None | not drawn | an empty slot, resting, gone home |
| Pose | `Place` as it is | deciding at a node; riders between deck and hand-off |
| Move | from `Place` to `Turn` over `Duration` | not used; snapshot interpolation for other games |
| Path | a curve at `From` to `To` over `Duration`, plus lane and weave | skiing |
| Queue | a place behind a queue's head | queueing |
| Attached | a frame of this frame's list, times the seat offset | riding |

Time stays exact: the shader receives the displayed instant as a whole second and a fraction and subtracts
`Start` as integers. Playback clocks are reduced to a phase per clip on the CPU in `f64`.

A clip set names four clips: straight, left, right and the one held at the end. The shader compares the
path's curvature with the record's threshold. The game computes the threshold from its own rule
(`SelectSkierAnimation`), so the rule stays in the module. The rule's small dependence on the slope (15 % at
most) becomes the run's mean slope, so a turn clip can switch slightly earlier or later than today. An injured
skier's record ends at the crash and holds the fall.

### The tables

| Table | Entry | Filled from | Rebuilt |
|---|---|---|---|
| Curves | a header, and per point 32 B: position, length so far, half width, cross grade, bend | runs: the corridor samples `Refresh` already converts (at most 128 per run), with points added so that no gap exceeds 5 m. An added point takes its height from the ground and everything else by interpolation, so the way and the turns stay as they are. Surface lifts and queues: the ground profiles `LiftVisuals::Line` and `GuestCrowd::Line` already hold | when the network, ground, lifts or content change, by the keys `Refresh` has |
| Queues | 64 B: head position, direction, row and column spacing, ground curve, **head ticket** | the lift's station and queue | head ticket every frame, the rest with the curves |
| Frames | 48 B, a 3 × 4 matrix | `LiftVisuals::Line::Grips`, the matrices the carriers are drawn with | every frame, for running lifts |

**Ropes need no curve for the riders.** They need the grips, and the CPU computes those anyway to draw the
carriers. A rider's record names its grip for the whole ride, because `PlaceRider` derives the same grip at
every instant.

**Queues move up without touching a guest.** A guest's ticket is the lift's `BoardedToday` plus its place
when the record is written. Its place now is its ticket minus the head ticket, which is `BoardedToday` plus the
boardings projected since the tick. The queue is first in, first out: guests leave it only by boarding, by a
turn-away that empties it, or at midnight. A turn-away and the midnight reset rewrite that queue's records.
Guests who give up waiting do not exist yet. When they do, only the guests behind one are rewritten.

**Turning needs no angles.** The heading is `flat + across × slope of the weave`, normalised. That equals
today's `atan2` plus `atan` and avoids their GPU precision. The weave's angle is reduced to one turn before the
sine, because GPU sines are only accurate there.

### On the GPU

1. `CrowdExpand.comp`, once per physical frame: evaluate each live slot at the displayed instant and write the
   member in today's 272-byte layout, with last frame's transform of the same slot as the previous one.
2. `CrowdCull.comp` per view and `CrowdShadowCull.comp` per shadow view, reading that buffer as they read the
   uploaded one today.

Keeping the member layout in the first version means no raster shader changes. Every storage binding number is
taken, so the pass borrows 16 and 21 to 26, as the crowd cull does.

## What must agree

| With | How |
|---|---|
| **Lift cabins** | Rider and carrier use the same matrix from the same array in the same frame. Riders of surface lifts take their height from the line's ground profile plus cross grade. Today they read the ground at the exact point; the test bounds the difference |
| **Picking** | One CPU function, `EvaluateCrowdMotion`, is the reference copy of the shader. Selecting a guest ([G-12](../../OloEditor/KestrelProject/docs/gameplay/guests-and-networks.md#g-12)) casts the ray against capsules at the positions it gives for the frame's displayed instant. That costs one mapping per click and no GPU readback |
| **Shadows** | `CrowdShadowCull` reads the same members and the tier the camera chose, so nothing changes. The caster's bounds are now a loop over all members. They become the union of the bounds of the curves, queues and lifts in use. Looser bounds cost at most an extra dispatch for a cascade |
| **Motion vectors** | The previous transform is last frame's result for the same slot, valid only if the ID matches and the frames are consecutive. That is right across a new record, a queue step, a corrected tick and a rebase, because positions are absolute. The previous bone pose follows the slot too, which ends today's reset when a clip changes |
| **Several views** | Expansion belongs to the world and runs once; culling and level of detail belong to the view ([the rule](../agent-rules/renderer-views-and-the-physical-frame.md)) |
| **Ray tracing** | No consumer: no records. With one, the CPU function supplies the transforms and today's rigid proxies stay, at today's cost. Writing the TLAS instances on the GPU, or merging a guest's ten parts into one instance, is separate work |

## Digest safety

- The game reads the simulation through const references and writes only its own runtime state, as today. The
  GPU never writes anything the simulation reads.
- Changed guests are found by comparing the presentation's own copy of a few fields with `Present` when the
  clock moved. The simulation is not touched. Above 100,000 guests a list of changed IDs is cheaper than the
  scan. It would live in the guests component, and it must then be neither saved nor digested, like
  `GuestHandoffs`.
- `KestrelInvariance` gets the stream as a variant beside `GuestCrowd` and `GuestCrowdMovingCamera`.

## Fallbacks

Each one is logged once and is visible in the profiler's counters. Only the last one can leave guests out, and it
says how many.

| When | Then |
|---|---|
| The expansion shader is missing or fails | the CPU function builds the members and uploads them, as today; the shader is retried at the crowd kernels' existing rate |
| A record names a curve, queue or frame that is gone (a run edited under a skier) | the game rewrites the record in the same frame as the table: a skier stands at the node it set off for, as today. The shader draws nothing for an index out of range, and the debug build counts it |
| The owner is morphing, blending or uses root motion | the individual path, with members from the CPU function |
| Buffer allocation fails while growing | keep the old buffers, draw the guests that fit, log the number that do not |

## Memory

One view, 21,313 guests; in brackets 200,000. Capacity slack is not included.

| Buffer | Today | With the stream | After one cull per body |
|---|---:|---:|---:|
| Uploaded members, per part | 58 MB (544) | - | - |
| Records | - | 1.4 MB (13) | 1.4 MB (13) |
| Members written by the GPU, two frames | - | 11.6 MB (109) | 11.6 MB (109) |
| Culled members, three tiers | 174 MB (1,632) | 174 MB (1,632) | 17 MB (163) |
| Curves, queues, frames | - | about 1 MB for 50 runs and 10 lifts | the same |

The culled members are a separate problem that the input does not solve (step 3 solves it, see the last column). Each part keeps its own list for each
tier, sized for every guest. The guests of a part's ten lists are the same, so one list per body and tier is
enough if the part's palette address moves from the member to the draw. This matters before the 100,000 rung:
the busy view's tracked peak was already 4.15 GB on 16 December, on a target card with 6 GB.

## The order of small pull requests

Each lands alone, keeps the picture and has its own evidence. Savings are upper bounds from the tables above.

| # | Change | Depends on | Effort | Expected in the close view |
|---|---|---|---:|---|
| 0 | Run the counter and take the missing profile ([below](#is-the-existing-profile-baseline-enough)). Put the result in this document | the build gate | 1 | - |
| 1 | No crowd ray records and no TLAS build without a ray tracing consumer. Keep the ray probe working by making it a consumer. **#2167** | #2135 (same file) | 2 | OpenGL up to 18.7 ms, Vulkan up to 48.1 ms |
| 2 | One upload and one dispatch per clip group for all ten parts, as `CrowdShadowCull` already does. **Written, as part of 3** | - | 2 | upload 58 MB to 5.8 MB |
| 3 | One batch per body with all clips in one palette. The clip becomes data of the member. Culled lists shared by the parts. **Written** | 2 | 5 | 300 dispatches to 3, 900 draws to 90, 157 MB less |
| 4 | `CrowdStream` with Pose and Move, `CrowdExpand.comp`, `EvaluateCrowdMotion`, slots, previous transforms | 3 | 5 | no matrices on the CPU |
| 5 | KESTREL writes poses, mapped on the worker threads | 4 | 2 | mapping and commit to about 1 to 2 ms (*estimate*) |
| 6 | Curves and Path: skiers become movement records | 5, and the counter | 3 | no work for 5,882 skiers between their decisions |
| 7 | Queue tickets and grips: queues and riders become records | 6, #2156, #2150 (`LiftVisuals`) | 3 | the same for 15,431 guests |
| 8 | The sub-pixel density tier | 3 only | 5 | the mountain view; a separate issue |

Pull requests 1 to 3 need no decision about the input and should start first. 1 is the largest saving for the
least work. If the counter argues against movement records, 6 and 7 are dropped and nothing before them is
wasted.

The skier's ten parts are also a content cost. Two material slots per body instead of ten would cut the crowd's
draws, and its ray instances, by five on every path. #1748 should set that as a limit for the production skier.

## Test plan

| What | Test | Pull request |
|---|---|---:|
| Nobody reads what is no longer written | Ray-traced guest shadows on Vulkan Deferred still appear (#2134's query test). Forward records no crowd instance and builds no TLAS. The ray probe still hits | 1 |
| Same picture | `CrowdVisualEvidence` with `OLO_CROWD_MATRIX=1`, OpenGL and Vulkan on Forward, Forward+ and Deferred, plus 4× MSAA and upscaling on Deferred. PNGs are inspected | 1 to 7 |
| Upload size | `crowdInputBytes` equals members × 272 (2), records × 64 (5), and **zero** on a frame without a tick while a queue moves up (7) | 2, 5, 7 |
| The CPU function equals `MapGuest` | every guest of the 1k rung at several instants of two ticks: position within 1 cm (height excepted between far apart run samples, where it now follows the ground), heading within 0.1°, the same clip except near the turn threshold | 5 to 7 |
| The shader equals the CPU function | GPU test in the style of `CrowdCullTest`: random records of every kind, read back. Same limits, on both backends. Times near zero and after 50 simulated years | 4, 6, 7 |
| Motion | with the clips paused, the velocity buffer is zero for a standing guest and right for a moved one, across a new record, a queue step, a clip change, a rebase, a pause, a speed change and Quick Load | 4, 7 |
| Cabins | at 100 instants including wind, a stop and a restart, each rider's root is its grip times the seat offset to 1 mm. T-bar riders stay within 5 cm of the ground query | 7 |
| Edits | a run or lift removed under its guests, a grade changed, a queue turned away, midnight: no guest at a stale place for a frame | 6, 7 |
| Digest | `KestrelInvariance` with the stream, camera still and moving, all scenarios | 5 to 7 |
| Fallbacks | a missing kernel is retried and gives the same picture from the CPU function | 4 |
| Cost | paired timing at Close and Mountain on the RTX 4090 and the RX 5600 XT, and the ladder, before 1 and after 3, 5 and 7 | 1 to 7 |

Each check gets a negative control. For example, breaking the weave in the shader only must fail the shader
test, and freezing the head ticket must fail the queue test.

## Is the existing profile baseline enough?

**The harness is. Most of its numbers are not.** #1757 still blocks #1928 on paper, but what #1928 needs from
it is on master: the scene, the busy world, the population ladder, the poses, the paired arms and the report.
One capture is missing.

- The [profile's tables](kestrel-busy-view-profile.md) are from 18 December, before #2104, #2112 and #2134. The
  close view was then 557 ms on OpenGL. It is 66 ms now. No later run on the RX 5600 XT exists, and that is
  the machine the acceptance names.
- #2134's pairs are a good RTX 4090 baseline for the frame and for the ray records. They do not list
  `Crowd::Submit`, `Crowd::CullDispatch` and `Crowd::UploadMembers`, where most of the remaining crowd time
  probably is.
- The ladder (5,000 to 200,000) has a campaign but no recorded result.
- **The stress scene has no guests on lift grips.** It never runs `LiftVisuals` on the counted world, so its
  3,203 riders use the straight-line fallback and the chairs are unrelated stand-ins. It can time the crowd but
  cannot show agreement with cabins. `LiftVisualBenchmark` can: it puts riders on built lines.
- The ladder's mover puts everyone on a run and never decides anything. That is the best case for movement
  records, so results need the busy world beside it.

Needed before the first pull request merges: `profile` and `ladder` on the RX 5600 XT and `profile` on the
4090 with OpenGL and Vulkan, at the branch's base commit. #1928 can drop `blocked_by: [1757]`.

## What the acceptance cannot meet

| Acceptance of #1928 | Problem | Proposed wording |
|---|---|---|
| CPU cost independent of the member count, apart from the upload | Poses cost CPU per guest per frame. Movement records cost per decision, and a scan per tick. With ray tracing on, every guest costs CPU | "on frames without a tick, with ray tracing off", and report tick frames separately |
| Presentation interpolates between the two latest snapshots | impossible with 60-second ticks ([above](#the-two-inputs-compared)) | "presentation shows the displayed instant exactly at any speed" |
| 32 to 48 bytes per member | 64 for a path | 64 |
| GPU and CPU cost **per tier** | near, mid and far draw in one pass, and no timer separates them | cost per population rung, and one run with each tier forced by its thresholds |
| OpenGL and Vulkan, before and after, on the RX 5600 XT | the runner's Vulkan driver lacks `VK_EXT_descriptor_heap` | OpenGL on the Radeon, both on the RTX 4090 |
| Upload bytes per simulation tick | poses upload per frame | per tick and per displayed frame |
| Density "reads correctly" at the full mountain | a judgement | the owner looks at the zoom in motion |

The rest can be met as written, including identical digests and a renderer that never writes its input.

**It will also not reach 16.6 ms.** In the last Radeon capture the close view's scene pass, depth prepass and
ambient occlusion read 25 ms on the OpenGL timers. Those timers can include CPU waits, so the GPU's share may be
smaller. If it is not, it becomes the limit once the CPU work is gone. That belongs to #1869 and needs cheaper
guest geometry, not a different input.

## Where the effort score is wrong

The score of 5 fits one part of the issue: the stream with poses. As written, the issue is at least an **8**. It
also asks for the density tier, which is a renderer feature of its own, and every part needs evidence on two
backends and three paths. Movement records come on top of that. So do the submission fixes, which the issue does
not mention. Proposed split, each a week or so with several pull requests:

| Issue | Content | Effort |
|---|---|---:|
| new | Crowd submission: no unread ray records, one upload, one batch per body (1 to 3) | 5 |
| #1928 | The stream with poses, and KESTREL on it (4, 5) | 5 |
| new, after the counter | Movement records for runs, queues and rides (6, 7) | 5 |
| new | Sub-pixel density tier (8) | 5 |

Confidence stays at 0.5 for the density tier and rises to 0.8 for the rest.

## Decisions for the owner

1. The split into four issues, and starting with the submission fixes.
2. The new acceptance wording above.
3. Whether to show the world one tick late. Today a skier who reaches a run's end stands there until the next
   tick decides what is next, up to one real second at speed 1. Then the skier jumps into the next run. Showing
   the finished tick instead would end both, but the screen would run one real second behind the clock and the
   panels at speed 1. This design keeps today's behaviour and works with either.
