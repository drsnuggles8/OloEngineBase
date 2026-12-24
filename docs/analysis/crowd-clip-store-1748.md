# What a clip costs the crowd, and a store that all bodies share (#1748)

Status: written on #1928's branch on 2026-12-23, together with its steps 2 and 3. **Not built, run or measured yet.** The old path stays
selectable until [the night measurement](#step-0-the-measurement) has decided, then it goes. [What was built](#what-was-built) says where
the code differs from this design. "Today" below is the code before, read at `ea1e8d16e`; the target figures are estimates and say so.
It goes with the input design of #1928 ([kestrel-crowd-input-1928.md](kestrel-crowd-input-1928.md)).

## Today

The crowd renderer keeps one `Batch` per **owner and clip** (`CrowdRenderer::m_Batches`). An owner is one body, so every
clip is stored again for every body. Each batch holds:

| What | Where | Size | Read by |
|---|---|---|---|
| Bone matrices of the whole clip, 60 a second | `CrowdClip::Atlas`, copied behind the members of **every part's three lists** (`CrowdCull::PrepareBuffers`) | 128 KiB per second of clip, times 3 lists, times the body's parts | near tier; a tier change; bodies whose vertices do not fit |
| Posed vertices, 60 a second | near tier, `BakeCrowdVertexFrames` | whole parts until 32 MiB per batch are full: 17 to 25 MiB | near tier: depth prepass, colour, G-buffer, velocity |
| Posed vertices, 9 per clip | mid and far tier. Both keep **every** vertex of the source mesh | 7 MiB together | mid and far: the same passes, and the shadow maps (`CrowdShadowCull.comp`) |
| 18 posed copies of the mesh | `BakeCrowdProxy` | 3 MiB | ray tracing only, since the shadow maps cull on the GPU (#2085) |

For one body, without the lists of members:

| | A 1.6 s clip | A 6 s clip | The 15 clips played before #1748 | The 21 it plays now |
|---|---:|---:|---:|---:|
| Today's skier, 10 parts | 41 MiB | 57 MiB | 657 MiB | 998 MiB |
| The new Loden, 4 parts | 30 MiB | 36 MiB | 485 MiB | 691 MiB |

The review of 23 December added four to the 21 (`Straight`, `SetOff` and two that join turns to it): about 130 MiB more for a
new body, computed the same way. The set has grown further since (`ClipNames()` in `GuestMotion.cpp`). Six new bodies would take
about 4 GB before that, and the card the game must run on has 6. The sums follow from the rows above; no capture
has confirmed them yet (step 0 reads the tracked peak of the memory owner `Crowd cull buffers`).

**Why the posed vertices exist.** They came with the crowd itself (`95040668f`, 24 November): re-skinning 5,000 actors in depth
and colour cost the RX 5600 XT 4.5 ms. That measurement covers all tiers together. It says nothing about the near tier alone,
which holds about half of the memory and, in a view of the mountain, a small part of the people. Nobody has measured it.
Selection outlines and picking do not read the cache: they work on the entity ID target the colour pass writes.

## The limits of the old path

Two limits hold the same tables down (#1748) on master, and still do in the clip batches. Neither changes the picture.

- **Middle tier: only the vertices it draws.** `MakeCrowdMidGeometry` dropped triangles and kept every vertex, so each of the nine
  poses and each ray tracing copy paid for all of them. The far tier always kept its own only. A body's clips now also share one
  mid and one far mesh, which depend on the body alone. The store uses the same geometry.
- **Near tier: one budget for all bodies and clips.** `CrowdRenderer::GetNearPoseBudget` is an eighth of the renderer's memory
  budget, or 1 GiB while none is known (OpenGL); `OLO_CROWD_NEAR_POSE_BUDGET_MB` sets it, and 0 draws the same as
  `OLO_CROWD_PATH=clips-near-bones`. A clip that finds no room is skinned from its bones. What was granted stays until the batch goes, so
  a clip that comes back computes nothing. The store has no near tables, so there the budget has no effect.

What a clip of the old path holds in main memory stays as long as its body is drawn at all, and so do the 18 ray tracing copies on the
card. The lists and tables on the card go when the clip has not been drawn for 600 frames (`CrowdRenderer::FinishView`).

`KestrelCrowdMemory.*` (`Kestrel-Tests`, opt-in) measures a resort with all four lifts, ten minutes at the watch speed. It draws with
the store unless `OLO_CROWD_PATH=clips` is set.

## The store

All bodies share the 22 joints and their inverse bind poses (`skier_motion.JOINTS`; the import test compares them). A skinning
matrix therefore depends on the clip and the time only, never on the body.

1. **One pose store per rig, not per batch.** Clips are keyed by rig (names, parents, inverse binds) and clip content. Bones are
   three rows of four floats: 48 bytes instead of 91. All 52 clips, 152.7 s at 60 poses a second: **9.3 MiB**, once. A 3.2 s clip
   is 0.2 MiB.
2. **Near draws skin from the store.** No posed near vertices.
3. **Mid and far keep nine poses, but of their own vertices.** `MakeCrowdMidGeometry` writes a compact vertex stream instead of the
   source's, and a posed vertex is 16 bytes (position in 16 bits a axis within the clip's bound, octahedral normal) instead of 68.
   *Estimate*, with the authored coarse level's vertex count standing in for the mid mesh: **0.3 MiB** per clip and body, 75 MiB
   for 21 clips on 12 bodies, 186 MiB for all 52. Tables are built on first use and the least recently used go above 96 MiB. A
   missing table falls back to the store, as a clip that does not fit does today.
4. **Ray tracing copies only while something traces rays.** #2167 already skips their records; the meshes should go the same way.

| | Today | With the store |
|---|---:|---:|
| A clip, for all bodies | 30 to 57 MiB **per body** | 0.2 to 0.4 MiB, plus 0.3 MiB per body that plays it |
| 21 clips, 6 new bodies | 4.1 GB | *estimate* 50 MiB |
| 52 clips, 12 bodies | - | *estimate* 105 MiB with the limit of 96 MiB |

The member lists are not in these sums. They are #1928's: one list per body and tier instead of one per part.

**Where it is bound.** The storage bindings are all taken (`ShaderBindingLayout.h`). The clip data sits behind the members of each
draw's instance buffer for that reason. Keep that: when all bodies share one list buffer per tier, with a first instance per
draw, the store lies behind it **once**. No shader needs a new binding, and `SkeletalDeformation.glsl` still reads
`instances[...]`. Only the bone layout and the packed vertex reads change there.

**Exactness.** Depth, colour, G-buffer and velocity must land on the same position to the bit (`invariant gl_Position`). They all
call `OloDeformSkinnedVertex`, so a change in that one place keeps it. A member that changes tier between two frames still
needs its previous pose from the other table: the store serves both.

## What was built

`CrowdPoseStore` (the clips in CPU memory), `CrowdStoreBuffer` (the buffer the draws bind), `CrowdBody` (one owner's geometry, clips and
clock) and `CrowdBodyCull` with `CrowdBodyCull.comp` and `CrowdBodyShadowCull.comp`. `SkeletalDeformation.glsl` still decides every
deformed vertex. Differences from the design above:

| Design | Built | Why |
|---|---|---|
| Clips keyed by rig and clip content | Keyed by the result: every skinning matrix of every frame within 0.00001 | It cannot miss an input. The three stand-ins give the same matrices exactly, and the six production bodies have the same rig and the same 79 clips to the bit |
| 48 bytes a bone, 9.3 MiB for all clips | 68 bytes, *estimate* 15 MiB with the coarse frames | A shader then picks a bone with an index and no branch. 0.09 MiB for a second of clip |
| 16 bytes a posed vertex, position in 16 bits an axis | 17 bytes: 19 bits an axis, a normal in 10 bits an axis | Three words, sixteen vertices a record. No word is a denormal or a NaN, because they are read as floats |
| Octahedral normal | The normal as skinning leaves it, not normalised | Skinning shortens a normal between two bones. Two directions without their lengths interpolate up to 18 degrees off the bones, so a guest's shading would jump when its table goes |
| One buffer that grows | At most 256 MiB at any moment, replaced buffers included (`kResidentLimitBytes`) | A replaced buffer lives until its frames are done. Tables wait until the lists and poses stopped growing, then the region grows once a frame for all that was asked. They are dropped when the lists or poses need the room |
| One list buffer per tier, a first instance per draw | One buffer for all lists and the store. A draw binds the range from its own list on | OpenGL drops the first instance here (`gl_InstanceIndex` becomes `gl_InstanceID`). It also saves the store's second and third copy |
| Mid and far keep every source vertex | Only mid did. It leaves them out now; far always had its own | read wrong in the source |
| A table per part | A table per tier for all parts | The parts share the members' pose addresses, so they need one index |
| - | A clip change keeps the member's bone motion | The batch per clip took the member for a newcomer |

A tier without a table (over the limit, or a mesh whose weights do not sum to one) is skinned from the store's coarse frames, so it looks
the same. Only a table that nobody has drawn for 60 frames may be pushed out. Both cases are logged once. The first frames of a scene
draw every tier from the bones, until the tables have come.

- **A member can have bones for one pose and vertices for the other**, when it starts a clip that has no table. The shader reads each
  address by its own tag, current and previous (`CrowdStoreShaderTest`).
- **Without memory** for a larger buffer the store keeps the one it has and asks again after 60 frames. What did not fit is skinned one by
  one, or from the bones. On both backends the check is `StorageBuffer::TryCreate`.
- **Ray proxies are all or none.** A clip with a pose that cannot be a mesh is drawn one by one while something traces rays.

## The seam with other branches

| Branch | What it changes | Agreement |
|---|---|---|
| `crowd-no-unused-rt-records-2167` | ray records in `CrowdRenderer.cpp` | lands first. Row 4 builds on its `WantsRayTracingRecords` |
| `crowd-member-stream-1928` | its step 2 (one upload for all parts) and 3 (one batch per body, the clip becomes data of the member) | step 3 **is** the place for the store. Do rows 1 to 4 as its first part: with one batch per body the member needs a clip's start and length in the store, nothing else |
| `model-submission-parallel-2106` | models, not crowds | none: it touches no crowd file |
| `kestrel-people-animation-1748` (this) | clips, and which clip a guest plays | no renderer code. A skier now needs **one** clip for its whole descent, held at the weave's own phase, so #1928's shader needs no turn threshold and no clip changes on the way down |

So this is one change in the crowd renderer with one owner, after #2167. *Estimate:* effort 5, together with #1928's steps 2 and 3
effort 8.

## Order, tests and measurements

| # | Step | Proof |
|---|---|---|
| 0 | Measure the near tier without posed vertices ([the run](#step-0-the-measurement)). It now comes after the build of 1 to 4 and before the old path is deleted | if near guests then cost more than 0.3 ms, decide with that number whether a small limit for near vertices is worth keeping |
| 1 | The store and its key; near draws read it | contract test: a store pose equals `Skeleton::m_FinalBoneMatrices` for every bone at key times (`CrowdPoseStoreTest`). GPU read-back as in `CrowdCullTest`, both backends (`CrowdBodyCullTest`), and the shaders' own decoder against the bones (`CrowdStoreShaderTest`) |
| 2 | Compact mid and far tables with a limit | position error below 1 mm, normal below 1 degree against the source. An evicted table changes no pixel: its tier reads the same frames from the bones |
| 3 | One list buffer per tier for all bodies | `CrowdVisualEvidence` with `OLO_CROWD_MATRIX=1`: OpenGL and Vulkan on Forward, Forward+, Deferred, with MSAA and upscaling. Paused clips give zero velocity |
| 4 | Memory as a test, not a promise | the owner `Crowd cull buffers` and the store's own stay under 300 MiB with 52 clips on 12 bodies, in every frame from the first; the old path must fail it (`CrowdMemoryEvidence`: it fails with one clip) |

The mean frame cost must not rise in either view on either card. If it does at step 1, step 0's measurement says where.

## Step 0: the measurement

Two questions. What do near guests cost when their vertices are skinned from the bones? And what does the whole change save? Both sides
of each pair run in one binary, so the Radeon needs no second branch.

| Probe | Side A | Side B | Answers |
|---|---|---|---|
| `ClipBatches` | the pose store | a batch per body and clip, as shipped before | what the change saves |
| `ClipBatchesNearBones` | a batch per body and clip | the same without posed near vertices | what those vertices are worth |

By hand, `OLO_CROWD_PATH=clips` and `clips-near-bones` select the two old variants in any build of the editor or the game.

Set `OLO_CROWD_NEAR_POSE_BUDGET_MB=8192` for the `ClipBatchesNearBones` pairs. Under the default budget
([the limits of the old path](#the-limits-of-the-old-path)) clips without room are skinned from their bones on side A too, and the pair
would show less than the vertices are worth. `ClipBatches` keeps the default, because that is what ships.

**Build** once, Release, with the module, on a commit that contains #2167 (without it the ray records hide the difference):

```powershell
cmake --preset dev-cached -DOLO_GAME_PROJECT=KestrelProject
pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command 'cmake --build build-cached --target OloEngine-Tests --config Release --parallel 6'
```

**Run on the RTX 4090** (a timing claim, 23:00 to 08:00). Scene `KestrelStress.olo`, 20,000 guests at 11:30, 1920 x 1080, Forward, speed 1,
each cell in a fresh process, the pairs in the order A, B, B, A. `close` is the view that matters: a station with its queue. `mountain`
has hardly a near guest. `Full` against itself is the control.

```powershell
foreach ($backend in 'opengl','vulkan') { foreach ($probe in 'Full','ClipBatches','ClipBatchesNearBones') {
    $out = "build-cached/crowd-paths/$backend-$probe"
    python scripts/perf/capture-amd-kestrel.py --campaign probes --arm $probe --pairs 4 --frames 120 --backend $backend --output $out
    python scripts/perf/report-kestrel.py $out > "$out.md"
} }
```

That is 80 cells. Shorten by backend if the night is full, never by frames.

**Run on the RX 5600 XT** (olo-ci, both slots free, outside 00:47 to 09:00 UTC), OpenGL only, because its driver lacks
`VK_EXT_descriptor_heap`. The branch has to be pushed. The campaign runs every probe:

```powershell
gh workflow run gpu-conformance-amd.yml --ref <branch> -f kestrel_benchmark=probes
```

The report refuses a pair whose sides did not draw with their own path in every frame (`crowdPath`, and the member uploads: once, or
once a part).

**Compare** per card, backend and pose, against the spread of the control:

| Number | Where | Expected |
|---|---|---|
| Frame p50 and p95 | `paired` in `report.json` | faster with the store: a tenth of the uploads and dispatches |
| GPU time of depth prepass and scene colour | `report.json`, GPU rows (OpenGL; Vulkan's nested rows can be missing) | `ClipBatchesNearBones` at `close` up; the limit is 0.3 ms |
| Crowd memory | the crowd path lines of the report; `memory.owners[]` for `Crowd pose store` and `Crowd cull buffers` | far below the batches |
| The picture | the last frame of each cell | the same but for snowflakes, no shimmer on near guests |

**Decide:**

| Result | Then |
|---|---|
| near guests cost at most 0.3 ms more from the bones | delete the batches per clip: `CrowdCull`, `CrowdCull.comp`, `CrowdShadowCull.comp`, `BakeCrowdVertexFrames`, `CrowdRenderer::Batch`, `CrowdDrawPath` and the two probes |
| more than that | first give the near tier tables in the store under a small limit of its own, measure again, then delete |
| the store is slower in either view on either card | keep the switch and find out why with the GPU rows |
