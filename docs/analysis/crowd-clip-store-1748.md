# What a clip costs the crowd, and a store that all bodies share (#1748)

Status: design, 2026-12-22. No code yet. The orchestrator decided the same day: #1928's branch builds it together with its step 3,
after #2167 has landed, and this document is the first part. Read from the source at `ea1e8d16e`; the target figures are estimates and say so.
It goes with the input design of #1928 (`docs/analysis/kestrel-crowd-input-1928.md` on its branch until it lands).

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
new body, computed the same way. Six new bodies would take about 4 GB before that, and the card the game must run on has 6. The sums follow from the rows above; no capture
has confirmed them yet (step 0 reads the tracked peak of the memory owner `Crowd cull buffers`).

**Why the posed vertices exist.** They came with the crowd itself (`95040668f`, 24 November): re-skinning 5,000 actors in depth
and colour cost the RX 5600 XT 4.5 ms. That measurement covers all tiers together. It says nothing about the near tier alone,
which holds about half of the memory and, in a view of the mountain, a small part of the people. Nobody has measured it.
Selection outlines and picking do not read the cache: they work on the entity ID target the colour pass writes.

## Until the store lands

Two limits hold the same tables down (#1748). Neither changes the picture, and the store replaces both.

- **Middle tier: only the vertices it draws.** `MakeCrowdMidGeometry` dropped triangles and kept every vertex, so each of the nine
  poses and each ray tracing copy paid for all of them. The far tier always kept its own only. A body's clips now also share one
  mid and one far mesh, which depend on the body alone.
- **Near tier: one budget for all bodies and clips.** `CrowdRenderer::GetNearPoseBudget` is an eighth of the renderer's memory
  budget, or 1 GiB while none is known (OpenGL); `OLO_CROWD_NEAR_POSE_BUDGET_MB` sets it, and 0 is step 0's arm B without
  a patch. A clip that finds no room is skinned from its bones. What was granted stays until the batch goes, so a clip that
  comes back computes nothing.

What a clip holds in main memory stays as long as its body is drawn at all, and so do the 18 ray tracing copies on the card. The lists
and tables on the card go when the clip has not been drawn for 600 frames (`CrowdRenderer::FinishView`).

`KestrelCrowdMemory.*` (`Kestrel-Tests`, opt-in) measures a resort with three lifts and several hundred day visitors, ten minutes at the watch speed.

Measured with it on 24 December, RTX 4090, Vulkan, 1920 x 1080, Release: six bodies, 899 guests, falls and patrol, 140 batches,
after ten minutes. Memory only, no timing:

| | Crowd on the card (highest) | Near copies in main memory |
|---|---:|---:|
| Without the two limits | 2,873 MiB (3,013) | 2,336 MiB |
| With them, budget 2,921 MiB (an eighth of what the card offers) | 2,834 MiB (3,108) | 2,613 MiB |

So a large budget saves nothing: the near tier takes the room the middle tier gives back, up to its 32 MiB a batch. A run with a
small budget, as a 6 GB card gets it, is still owed.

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
| 0 | Measure first: the near tier without posed vertices ([the run](#step-0-the-measurement)) | if near guests then cost more than 0.3 ms, decide with that number whether a small limit for near vertices is worth keeping |
| 1 | The store and its key; near draws read it | contract test: a store pose equals `Skeleton::m_FinalBoneMatrices` for every bone at key times. GPU read-back as in `CrowdCullTest`, both backends |
| 2 | Compact mid and far tables with a limit | position error below 1 mm, normal below 1 degree against the source. Evicting a table in use changes no pixel beyond the tier's own error |
| 3 | One list buffer per tier for all bodies | `CrowdVisualEvidence` with `OLO_CROWD_MATRIX=1`: OpenGL and Vulkan on Forward, Forward+, Deferred, with MSAA and upscaling. Paused clips give zero velocity |
| 4 | Memory as a test, not a promise | the owner `Crowd cull buffers` and the store's own stay under 300 MiB with 52 clips on 12 bodies; today's code must fail it |

The mean frame cost must not rise in either view on either card. If it does at step 1, step 0's measurement says where.

## Step 0: the measurement

One question: what do near guests cost when their vertices are skinned from the bones, and how much memory does that free?

**The change** is [at the end of this page](#the-change-to-measure-with). It is for measuring only and never merged. It is not
compiled yet. With it, `OLO_CROWD_NO_NEAR_VERTICES=1` leaves out the near tier's posed vertices; without the variable nothing
changes. Every clip that is baked logs `[Crowd] posed near vertices: 0` or `1`: check it in both arms.

**Build** once, Release, on the commit #2167 merges as (without its fix the ray records hide the difference), with the module:

```powershell
cmake --preset dev-cached -DOLO_GAME_PROJECT=KestrelProject
$page = Get-Content docs/analysis/crowd-clip-store-1748.md -Raw
[IO.File]::WriteAllText("$PWD/build-cached/near.patch", [regex]::Match($page, '(?s)```diff\r?\n(.*?)```').Groups[1].Value.Replace("`r`n", "`n"))
git apply build-cached/near.patch
pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command 'cmake --build build-cached --target OloEngine-Tests --config Release --parallel 6'
```

**Run on the RTX 4090** (a timing claim, 23:00 to 08:00). Scene `KestrelStress.olo`, the integrated world of 20,000 guests at 11:30,
1920 x 1080, Forward, native. `close` is the view that matters: a station with its queue. `mountain` has hardly a near guest and must
not change. Speed 1 runs 120 frames after 96 to warm up, each cell in a fresh process. A is today's code, B has the variable set.
A against A is the control: the same command twice, nothing changed.

```powershell
$arms = 'A','B','B','A','A','B','B','A','A','A'          # four pairs, alternating, then the control
foreach ($backend in 'opengl','vulkan') { foreach ($pose in 'close','mountain') { for ($i = 0; $i -lt $arms.Count; $i++) {
    if ($arms[$i] -eq 'B') { $env:OLO_CROWD_NO_NEAR_VERTICES = '1' } else { Remove-Item Env:OLO_CROWD_NO_NEAR_VERTICES -ErrorAction SilentlyContinue }
    $out = "build-cached/near/$backend-$pose-$i-$($arms[$i])"
    python scripts/perf/capture-amd-kestrel.py --campaign profile --pose $pose --backend $backend --output $out
    python scripts/perf/report-kestrel.py $out > "$out.md"
} } }
Remove-Item Env:OLO_CROWD_NO_NEAR_VERTICES -ErrorAction SilentlyContinue
```

That is 40 runs of two cells. Shorten by backend or pose if the night is full, never by frames.

**Run on the RX 5600 XT** (olo-ci, both slots free, outside 00:47 to 09:00 UTC). The workflow takes no variable, so it needs two branches:
one with the patch, one with the patch and `posesNearByDefault = false`. Dispatch each twice, in the order A, B, B, A:

```powershell
gh workflow run gpu-conformance-amd.yml --ref <branch> -f kestrel_benchmark=profile
```

The Radeon runs OpenGL only: its driver lacks `VK_EXT_descriptor_heap`.

**Compare** per card, backend and pose, medians of the four pairs beside the spread of the control:

| Number | Where | Expected |
|---|---|---|
| Frame p50 and p95 | `report.json` | unchanged within the control |
| GPU time of depth prepass and scene colour | `report.json`, GPU rows (OpenGL; Vulkan's nested rows can be missing) | at `close` up; the limit is 0.3 ms |
| Tracked graphics memory, and the owner `Crowd cull buffers` | `trackedBytes`; `memory.owners[].gpuPeakBytes` | down by 17 to 25 MiB for every clip and body in play |
| The picture | the last frame of each cell | the same but for snowflakes, no shimmer on near guests |

With this branch merged first, the crowd plays the linked turns and the new waiting clips, so the memory difference is larger than on
master. Say in the report which one was measured.

### The change to measure with

```diff
diff --git a/OloEngine/src/OloEngine/Renderer/Crowd/CrowdRenderer.cpp b/OloEngine/src/OloEngine/Renderer/Crowd/CrowdRenderer.cpp
index 02515ef75..781450bed 100644
--- a/OloEngine/src/OloEngine/Renderer/Crowd/CrowdRenderer.cpp
+++ b/OloEngine/src/OloEngine/Renderer/Crowd/CrowdRenderer.cpp
@@ -14,6 +14,7 @@
 #include "OloEngine/Renderer/RayTracing/RayTracingTypes.h"
 
 #include <array>
+#include <cstdlib>
 #include <atomic>
 #include <cmath>
 #include <limits>
@@ -175,8 +176,15 @@ namespace OloEngine
             if (parts > std::numeric_limits<i32>::max() / 3)
                 return false;
             VertexFrames.SetNum(parts * 3);
+            // MEASUREMENT ONLY (docs/analysis/crowd-clip-store-1748.md, step 0): near guests skin from the bones.
+            constexpr bool posesNearByDefault = true; // false on the Radeon's second branch
+            const char* off = std::getenv("OLO_CROWD_NO_NEAR_VERTICES");
+            const bool posesNear = off ? off[0] != '1' : posesNearByDefault;
+            OLO_CORE_INFO("[Crowd] posed near vertices: {}", posesNear);
             for (u32 tier : { 1u, 2u, 0u })
             {
+                if (tier == 0u && !posesNear)
+                    continue;
                 for (i32 part = 0; part < parts; ++part)
                 {
                     auto& frames = VertexFrames[part * 3 + static_cast<i32>(tier)];
```
