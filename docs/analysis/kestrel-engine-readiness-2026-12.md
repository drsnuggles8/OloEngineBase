# OloEngine production readiness for KESTREL (review, 2026-12-02)

A focused review of which engine work KESTREL needs, measured against the approved design, and which
engine work it can do without. Master at `98c68d79f`. Inputs: [north-star.md](../process/north-star.md),
[development-policy.md](../process/development-policy.md),
[ADR 0027](../adr/0027-kestrel-lives-in-the-engine-repo-as-a-second-project.md),
[backlog audit v0.3](../../OloEditor/KestrelProject/docs/validation/backlog-audit-v0.3.md), the open and
relevant closed issues, PR #1788's crowd evidence, the foliage and acceptance baselines in
`docs/analysis/`, and the engine source. Active work: one worktree (#1920, fleet tooling), no KESTREL
branch in flight.

**Status: decided and applied on 2026-12-02.** The owner's decisions and the tracker changes made from
them are in §13; where §13 differs from a proposal in §1–§11, §13 wins. The milestone date, hardware,
population targets and full-game ambition are unchanged.

Evidence classes: **[src]** verified in source at `98c68d79f`; **[PR]** measured in a merged PR or a
committed analysis; **[tracker]** read from GitHub on 2026-12-02; **[proposal]** not built or measured.

---

## 0. Summary

Seven engine items stand between the current engine and the slice. Two are new findings that no issue
owns. Everything else the review looked at is either already owned with the right scope, or is
discretionary and should stay out of the milestone.

| # | Finding | Class | Owner today |
|---|---|---|---|
| 1 | **The KESTREL ship backend on the target class is undecided and unverified.** Vulkan requires `VK_EXT_descriptor_heap` and Vulkan 1.4 with no fallback (ADR 0010). The only target-class runner is Linux/Mesa, where the Vulkan backend cannot run, so every RX 5600 XT number so far is OpenGL. Whether Windows GTX 1660 / RX 5600 drivers expose the extension has not been checked. The answer decides whether #1840 (GL foliage 2.2–2.9× Vulkan) is game-critical and whether #1798 (Vulkan upscaling) matters at all. | game-critical (decision) | **none** |
| 2 | **The crowd renderer's input does not scale to 20,000 moving, simulation-driven guests.** Members are 272-byte `InstanceData` records with three CPU-built matrices, animated on the owner's clock plus a fixed phase. Fine for 5,000 static-placement stand-ins; at 20,000 moving members it is about 5.4 MB of CPU-built transforms per frame, and 54 MB at 200,000. It needs a compact simulation-driven member stream, transforms built on the GPU, and a sub-pixel tier for the full-mountain view. | game-critical | **none** (#1863 is the CP1 binding; #1749 closed) |
| 3 | **No issue owns production art for lifts, stations and buildings.** #1748 owns the skier; #1744 explicitly excludes production art; buildings are tinted build boxes (PR #1784). The slice is "photoreal". The asset pipeline also has three concrete gaps: auto-LOD skips any multi-submesh mesh, there is no shared Blender build library, and there is no machine-checked licence register for a proprietary game. | game-critical for CP6, parallel now | partial (#1748) |
| 4 | **Runtime UI has no data layer.** No binding (#457 closed on navigation only), no virtualised table or list, no chart, tooltip or theme asset. #1753 names these as engine needs, but inside an effort-3 HUD issue. | game-critical for CP2/CP3 screens | #1753 (under-scoped) |
| 5 | **Terrain is not yet a 10 km strategy-view terrain.** The streamer keeps a 3-tile radius and 25 tiles, with no far field; procedural generation caps at 4096². Gameplay edits must be CPU-authoritative and deterministic, while today's fast edit path is the GPU brush. | game-critical | #1733, #1855 (amend) |
| 6 | **Forest is the largest measured rendering risk.** On an RTX 4090, foliage costs 7.3–19.5 ms per 1080p frame with CSM, of which shadow casters are 4.3–10.4 ms [PR, #1391]. #1734 budgets 2.5 ms on a card several times slower. #1911 makes foliage pop after every camera cut, which a strategy camera does constantly. | game-critical | #1734; #1911 (maintenance) |
| 7 | **#1757 has no scene yet**, and nothing lets it measure 20,000 moving members before the guest simulation exists. | game-critical, now | #1757 (amend) |

**Virtual geometry (#654 and children) stays optional research.** None of KESTREL's three candidate
workloads gains enough from it at strategy-camera distances to justify promotion: static
infrastructure, repeated moving rigid assets and skinned crowds. One cheap experiment on the hut pilot
asset settles the static case (§1). **#434 texture-mip streaming stays out** unless #1757 measures VRAM
pressure; a per-asset texture budget in the pipeline is the cheaper first control (§5).

Recommended engine order, with gameplay continuing in parallel: #1757 with the stress scene and the
backend check (now) → crowd member stream (after #1757's synthetic ladder) → UI data layer (before
CP2) → terrain far field and forest (#1733, #1734, #1911, as already ranked) → art pipeline pilot in
parallel throughout. §9 has the full table.

---

## 1. Virtual geometry (#654, #1143, #1152–#1155)

**What exists [src, tracker].** A visibility-buffer VG pipeline at core parity with Nanite: cluster DAG,
GPU cull, software and hardware raster, two-pass HZB occlusion, VSM clip levels (#1149), skinning for
raster (#1150, ADR 0024), on-disk paging (#1151), a fixed RT proxy (#1144). Open: the per-instance,
per-view cull (#1143), WPO (#1152), tessellation (#1153), spline/landscape (#1154), programmable raster
(#1155), hardware-raster rejects (#1049), skinned/emissive RT (#1525). Morph targets are rejected and
no issue owns that (#654 comment of 2026-10-10).

**Confirmed limitations that matter for KESTREL.**
- The cluster cull is one dispatch per instance per view (`VirtualGeometryPass`, #1143's verified
  description). A resort has hundreds of towers and thousands of carriers; VG cost grows with instance
  count, the opposite of what repeated assets need.
- VG casters reach VSM clip levels only; with VSM local lights on, a VG caster casts no lamp shadow
  (`VirtualShadowMap.h:390-395` per #1143). VSM is off by default.
- Deformed (skinned) clusters are kept off the software rasterizer (#1155 comment), so skinned VG keeps
  only the hardware path, which is exactly what classic skinned LOD already uses.

**Against the three KESTREL workloads.**

| Workload | Screen size in the busiest views | VG benefit | Recommendation |
|---|---|---|---|
| Static infrastructure (huts, stations, hotels, towers) | a hut at 1 km is ~20 px; close views of a station are the exception | no LOD authoring; detail in close-ups | classic auto-LOD and instancing by default; **one experiment** (below) |
| Repeated moving rigid assets (chairs, T-bars, groomers) | carriers are a few pixels; thousands move every frame | none: per-instance cull, every frame | classic instancing with GPU-side placement along the rope (§3) |
| Skinned crowds | a 1.8 m skier is ~0.2 px at 8 km, ~3.4 px at 500 m (60° vertical FOV, 1080p) | none: sub-pixel members, no SW raster for skinned clusters | no; see §4 |

**Generic spline and terrain capabilities KESTREL does need, none of them virtualised:** the rope
sag (catenary) helper and terrain-profile sampler (#1741), the rope and instanced-carrier renderer
(#1744), and a spline-corridor-to-terrain-mask rasteriser (§3) for forest clearing, piste appearance,
overlays and grading regions. #1154's VG spline meshes serve none of these.

**Experiment (optional, cheap).** When the Alpine hut pilot asset exists (§2), place 50–200 instances
in the stress scene (§8) as classic auto-LOD and as VG, and compare GPU time, VRAM and close-view
quality at the five strategy poses and one close pose on the RX 5600 XT and the reference box. If VG
does not win at strategy distances, record that on #654 and leave the family where the rank puts it.
If it wins only close up, it remains a preset option, not a dependency.

**Classification.** Optional research. #654, #1143, #1152–#1155, #1049 and #1525 stay in
`optional_rendering`.

**Proposed tracker changes.**
- #654: a comment recording this analysis and the experiment, without changing scores.
- #1154: a note that KESTREL's spline needs (ropes, corridors, profiles) are classic and owned by #1741,
  #1744 and #1742, so they give #1154 no caller.
- #1143: a note that it becomes relevant to KESTREL only if the hut experiment adopts VG for static
  content with high instance counts.

---

## 2. Asset production

**Reuse [src].**
- **Headless, deterministic Blender generators**, one per asset, with a README carrying references,
  licences, budgets and a transactional publish (e.g. `SandboxProject/Assets/Models/DriftHarbourCrane/`:
  Blender 5.3 `-b --factory-startup --offline-mode`, staged publish with rollback). Eleven generators
  total 16k lines (`Dog/build_dog.py` 3,740, `DriftBoat/build_drift_boat.py` 2,749).
- **Import and cooking.** Assimp/glTF, USD, Alembic and MaterialX interchange (`Asset/Interchange/`); a
  binary mesh cache (`Asset/MeshCache.h`); BC7/BC5/BC6H texture cooking with mip chains (#440, PR #626);
  asset packs (`AssetPackBuilder`); a placement asset for instance sets (`InstancePlacementAsset`).
- **Automatic LOD with pixel-error selection** (#711): `MeshOptimization::GenerateAutoLODGroup`, called
  from `ModelImporter.cpp:311`, with selection in `Renderer/LOD.h`.
- **Impostors**: an octahedral impostor baker (`Renderer/Impostor/ImpostorBaker`), used by foliage.
- **Prefabs** with nested prefabs and override apply/revert (`Scene/Prefab.h`, MCP `olo_prefab_*`).
- **Agent tooling**: 169 MCP tools, including `olo_asset_import`, `olo_asset_reimport`,
  `olo_asset_import_settings`, `olo_asset_pack_build`, `olo_benchmark_capture` and `olo_memory_report`;
  `oloctl` for read-only shell access.
- **Licence fields for fetched assets** in `scripts/assets/asset-manifest.json`.

**Confirmed limitations [src].**
- **Auto-LOD skips multi-submesh meshes.** `BuildAutoLODChain`, `GenerateLODMesh` and
  `GenerateLODMeshWithAttributes` warn and return LOD 0 only when a `MeshSource` has more than one
  submesh (`MeshOptimization.cpp:415`, `:533`, `:928-933`). A building with several materials gets no
  LODs unless the importer splits primitives into separate mesh sources, which the pilot must check.
  *Resolved by #1927:* the generators now simplify per submesh with the shared borders locked, and the
  importer, the editor button and `SelectLODMesh` accept multi-submesh meshes.
- **No shared generator library.** Each generator re-implements glTF writing, materials and publishing;
  the only cross-script import is `from build_bernese import Gltf, ramp, normalize`. Bespoke generators
  suit hero assets; a resort needs a family of 1950s variants.
- **The mesh cache keys on size and modification time**, not on content (`MeshCache.h:19`), and it sits
  per worktree under `assets/cache/`. There is no shared derived-data cache.
- **No prefab variants** (a prefab derived from another with overrides); nesting and per-instance
  overrides exist.
- **Collision cooking produces one convex hull or a triangle mesh** (`MeshCookingFactory.h:112`), with
  no convex decomposition. KESTREL's buildings need footprints, picking and the camera sweep, not
  dynamic physics, so this is not a gap for the slice.
- **No licence register for project assets.** KESTREL is now proprietary (PR #1919) and goes to
  external Steam testers at CP3 (#1868), so every third-party asset needs a licence that permits
  commercial distribution, checked by a tool rather than by README prose.

**Ownership [tracker].** #1748 owns the skier and its clips. #1863 owns a licensed stand-in. #1744
owns functional lift visuals and says "production art is not" required. **Nothing owns production
lifts, stations, huts or other buildings**, yet #1869 (CP6) gates on the photoreal slice.

**Proposed pipeline [proposal].** One reproducible path from source to validated, packed asset:

1. **Source**: a Blender generator under `KestrelProject/Assets/<Kind>/<Name>/build_*.py`, or a sourced
   model with its licence entry. Generators import a shared helper module (glTF export, the 1950s
   material library, publishing, budget report) instead of copying it.
2. **Material library**: a small set of KESTREL materials (painted steel, galvanised steel, larch
   boards, shingles, stone, snow-dusted variants), each with one texture budget.
3. **Import**: through `olo_asset_import` with saved import settings. Auto-LOD runs per submesh, or
   primitives are split at import.
4. **Validate headlessly and fail loudly**: metric scale and +Y up, pivot convention, triangle and
   texture budgets per kind, LOD chain present with monotone error, collision or footprint present,
   licence entry present and on the allowlist, and a turntable plus a strategy-distance capture.
5. **Pack**: into the KESTREL asset pack; the content fingerprint (#1843) covers definitions, not art.

**Pilot assets.**
- **Ropeway**: a 1950s single chair or T-bar line (towers, sheaves, one carrier, valley and top
  stations). It exercises instancing, rope rendering (#1744) and tower placement (#1741).
- **Alpine hut**: multi-material and seasonal (snow on the roof). It exercises multi-submesh LOD, the
  material library and the VG experiment (§1).
- **Skier**: the #1748 character. It exercises skinned import, retargeting, crowd mid-mesh
  simplification (`CrowdMidGeometry.cpp`) and licence recording.

**Expected benefit.** Each later asset is a parameter change plus validation, not a new 1–4k-line
generator; nothing unlicensed reaches a Steam build; LOD and texture budgets are enforced at import
rather than found in #1757.

**Measurements.** Time from generator change to validated asset in the editor; cold import of the
KESTREL project in a fresh worktree (this decides whether a shared derived cache is worth building);
per-asset GPU cost at the strategy poses.

**Classification.** The art itself is game-critical for CP6. The pipeline pilot is a useful parallel
improvement that should start now, because #1748 is startable and art is the longest-running content
track. A shared derived cache and prefab variants are optional until measured.

**Proposed tracker changes.**
- **New, milestone (owner approval required):** *KESTREL 1950s production art: lifts, stations and
  buildings*. Blocks #1869. Effort 5. Its first deliverable is the pipeline pilot (ropeway and hut) with
  the validation step and the licence register. Engine part: the per-submesh auto-LOD fix and the
  validation tool. Game part: the assets and the material library.
- **New engine bug, maintenance:** *Auto-LOD returns LOD 0 only for multi-submesh meshes*. Effort 2.
  This could also go into the art issue as its own commit.
- **#1868:** an acceptance line requiring every shipped third-party asset to have a register entry with
  a licence that permits commercial distribution.
- **#1748:** state that it uses the pilot's validation step.

---

## 3. Terrain and construction

**Reuse [src].**
- `TerrainData`: CPU height queries (`GetHeightAt`, `GetNormalAt`, `SampleSlopeDegrees`), a height-content
  revision counter for derived caches (#1033), region uploads (`UploadRegionToGPU`), and one documented
  CPU/GPU sync point (#716).
- Jolt height-field updates after sculpts and on streamed tiles (#469, `JoltScene.cpp:804-852`).
- The GPU quadtree, the LOD metric, the terrain virtual texture and `TerrainShadowLod`.
- **Deterministic foliage placement with stable identities**: plants are keyed by (layer, placement
  signature, cell), so a regeneration keeps ids (`FoliageInstanceRegistry.h`). Layers have an
  **exclusion splatmap channel** (`FoliageLayer.h:93`, used in `FoliagePlacement.cpp:417`), so writing a
  cleared corridor into that channel removes exactly the plants in it, at every LOD, after regeneration.
- `IBuildCommand` / `BuildHistory` and the strategy camera from PR #1784
  ([strategy-build-tools.md](../guides/strategy-build-tools.md)). #1850 replaces their contract.

**Confirmed limitations [src].**
- **No far field.** `TerrainStreamerConfig` defaults to `LoadRadius = 3` and `MaxLoadedTiles = 25` with
  256 m tiles (`TerrainStreamer.h:52-55`): about 1.8 km around the camera, against a 10 km massif in
  frame. #1733 owns this.
- **Resolution caps.** `TerrainGenerator` clamps to 4096² (`TerrainGenerator.cpp:28`), which is 2.4 m
  spacing over 10 km. GLO-30 is 30 m, so the import (#1732) has to upsample and add detail anyway.
  4096² f32 is 64 MiB of CPU heights, small against 16 GB.
- **The fast edit path is GPU-authoritative.** During authoring the GPU heightmap is the truth and the
  CPU mirror syncs lazily (`TerrainData.h`, #716). Gameplay grading (#1855) must be digest-stable
  across vendors and headless runs (G-17), so the authoritative edit must be applied on the CPU, with
  the GPU copy derived from it. The GPU brush stays an authoring tool.
- **Terrain undo is editor-only** (`TerrainTextureUndoStack`, brush and erosion undo); there is no
  region-delta snapshot a #1850 transaction can own and save.
- **No erase-by-shape foliage API**, but the exclusion channel makes one cheap (above).

**Ownership.** #1733 (LOD, streaming, the residency-independence test), #1855 (grading, clearing,
transactions), #1742 (corridors), #1741 (catenary, profile sampler), #1850 (transactions), #1845
(network queries).

**Expected benefit.** One engine edit primitive serves grading, clearing, overlays and saves; real
terrain enters gameplay as soon as #1732 lands.

**Measurements.** The five strategy poses (#1733); the cost of one 30 m × 1 km corridor edit (CPU apply,
GPU upload, physics update, foliage regeneration) on the target CPU; save size of terrain and forest
deltas (#1862).

**Classification.** Game-critical, already owned. The changes below are amendments, not new scope.

**Proposed tracker changes.**
- **#1855 amendment:** the authoritative terrain edit is a CPU region delta applied deterministically,
  with GPU, LOD, streaming-tile and physics copies derived from it through the revision counter. The
  delta is what the transaction stores, undoes and saves. Forest clearing writes the exclusion channel
  from the same corridor mask rather than adding a per-plant erase list.
- **#1742 amendment:** the engine part includes a *spline-corridor-to-terrain-mask* rasteriser
  (variable width, falloff), consumed by #1855 (clearing, grading region), #1754 (overlays) and
  #1738 (groomed appearance).
- **#1733 amendment:** name the far-field gap explicitly (`LoadRadius`, `MaxLoadedTiles`) and record the
  chosen heightfield resolution for the 10 km mountain, so #1732 imports to it.

---

## 4. Crowd rendering and animation

**Reuse [PR #1788, src].** Shared bone palettes for near members; a simplified mid mesh with an optional
pre-skinned vertex cache (32 MiB cap per batch); animated far splats; per-view GPU frustum and tier
selection with hysteresis (`m_NearPixels` 32, `m_FarPixels` 14); stable member ids; previous poses for
motion vectors; CSM, VSM and GPU Scene support; OpenGL and Vulkan. On the RX 5600 XT at native 1080p,
5,000 members added 2.876–2.885 ms GPU, with 2.59–2.63 ms of CPU submission.

**Confirmed limitations [src].**
- **The member format is a 272-byte `InstanceData`** (`InstanceData.h:165`): world, normal and previous
  matrices built on the CPU. The scene merges inline and asset placements into one buffer and caches the
  merge while inputs are unchanged (`Scene.cpp:17691` onward). Moving every member every frame defeats
  the cache: 5.4 MB of matrices per frame at 20,000, 54 MB at 200,000.
- **Animation is the owner's clock plus a per-member phase** (`CrowdAnimationComponent`, the `Custom`
  float), with an optional clip override per placement. A guest that starts queueing or falls has to
  change its record. There is no per-member clip time from the simulation.
- **The CPU submission cost at 20,000 is unmeasured.** 2.6 ms at 5,000 was measured with static
  placements. The policy forbids extrapolating linearly; the point is that nobody knows yet, and the
  number matters inside a 16.6 ms frame that also holds the simulation.
- **No sub-pixel representation.** In the full-mountain view most skiers are under one pixel (§1 table).
  Far splats at under 14 px still draw one primitive per member, which aliases and shimmers at sub-pixel
  size under TAA.

**Simulated versus visible population.** G-17 forbids simulation LOD by camera distance, so the
simulated population is always the full 20,000 (or 100–200k). Presentation cost should scale with
pixels and visible members, not with the simulated count:
- **Close view over a lift station**: hundreds of members in near and mid tiers; animation quality matters.
- **Full-mountain view**: all members in frame, almost all sub-pixel; what reads is density and flow.
  An aggregate density layer serves it better than per-member splats: members splatted into a
  terrain-space or screen-space density buffer and shaded as a soft crowd tone. This also shows the
  information the player needs (where the crowd is).

**Approaches compared.**

| Approach | 20k slice | 100–200k ambition | Verdict |
|---|---|---|---|
| Classic animated LOD (today) with the current 272 B input | renderer GPU cost probably fine; CPU and upload cost unmeasured, at risk | upload alone 54 MB per frame | keep the tiers, replace the input |
| Skinned virtual geometry | per-instance cull dispatches; no SW raster for skinned clusters; sub-pixel members gain nothing | worse | no |
| **Hybrid: compact member stream, GPU-built transforms, existing tiers, a sub-pixel density tier** | CPU cost roughly independent of members; ~32–48 B per member | 6–10 MB per simulation tick, which can run below the frame rate with GPU interpolation between snapshots | **recommended** |

The compact stream holds per member: position, heading, velocity or the previous snapshot, activity
or clip id, clip time or phase, variant (body, clothing) and a stable id. Presentation interpolates
between the two latest authoritative snapshots, so the render rate is independent of simulation speed
and presentation never writes gameplay state (#1863's rule). Lift carriers (#1744) can use the same
idea with (lift id, rope arc length) per carrier and the rope curve evaluated on the GPU.

**Ownership.** #1863 binds simulation to the renderer for CP1 at functional quality. #1748 owns the
skier. #1869 is the final gate. **Nothing owns the scalable input format or the sub-pixel tier.**

**Measurements.**
- In #1757, with a synthetic deterministic mover and no simulation: the ladder 5k, 20k, 50k, 100k and
  200k moving members at the five poses on the RX 5600 XT, recording CPU submission, upload bytes and
  GPU time per tier.
- The same ladder after the change, plus visual checks of the sub-pixel tier in motion and in zoom
  transitions.

**Classification.** Game-critical engine prerequisite for #1869. The 200k part is measurement only
(stress), with no pass or fail, matching #1747.

**Proposed tracker changes.**
- **New, engine, milestone (owner approval required):** *Crowd renderer: a compact simulation-driven
  member stream with GPU-built transforms and snapshot interpolation, and a sub-pixel density tier*.
  Effort 5. Blocks #1869. Measured on #1757's ladder. Engine work under ADR 0027 §3 ("crowd
  rendering"). #1863 can start on the current path for CP1 and switch when this lands; the switch is
  part of this issue.
- **#1863 amendment:** CPU submission cost is reported separately from GPU cost, with the population
  ladder.
- **#1744 amendment (optional):** carriers use a parametric placement (lift, arc length) evaluated on the
  GPU, if the 0.5 ms budget for 10 lifts needs it.

---

## 5. Memory and streaming

**Reuse [src].** `RendererMemoryTracker` (#1342) accounts live, pooled and in-flight renderer
allocations. `RendererMemoryBudget.h` (#1343) admits screen-sized technique memory against a device
budget along one documented ladder and never edits the request. `olo_memory_report` and
`olo_memory_budget_set` expose both. Region byte budgets and load cancellation (PR #1534), groom and
vegetation representation residency (PR #1571, `RepresentationStreaming.h`), terrain virtual texture
residency, VG disk paging (#1151), and BC-compressed textures with mips (#440).

**Confirmed limitations [src, tracker].**
- The admission ladder covers **techniques** (ReSTIR, RT, SSR, bloom and so on), not **content**:
  textures and meshes load whole and at full resolution (#434's 2026-10-10 status: no texture-mip
  streaming code; non-VG meshes load whole).
- The foliage floor measured 371 MB of GPU memory before #1581's fix, 320 MB of it cull streams
  [PR, #1391]. That is the right order of magnitude to budget for a forest belt.
- No KESTREL-scale memory measurement exists: no scene, no 6 GB device run.

**Analysis.** KESTREL's content set is small and repetitive: one valley, one era's buildings, a few
tree species, one character family. With BC7 at 1 byte per pixel, a 2048² texture with mips is about
5.6 MB, so 300 unique 2K textures are about 1.7 GB. On a 6 GB card that is manageable if the art
pipeline enforces per-kind texture budgets (§2), and it does not justify texture-mip streaming before
a measurement says otherwise. RAM is not a concern at this scale: 64 MiB of heights, the simulation and
the asset set fit easily in 16 GB.

**Ownership.** #1757 already says to move #434 and further #1343 work into the milestone if the
benchmark exceeds 6 GB. That rule is correct and stays.

**Measurements.** Peak and steady VRAM and RAM in the stress scene (§8), split by category (textures,
meshes, foliage streams, terrain VT, render targets, crowd) via `olo_memory_report`, at the default
preset and at Ultra.

**Classification.** Measurement now (inside #1757); texture-mip streaming is optional until measured.
Shared derived caches are a developer-productivity item (§2), not a runtime one.

**Proposed tracker changes.**
- **#1757 amendment:** state the trigger as a number: move #434 in if peak VRAM at the default preset
  exceeds 5.0 GB (leaving headroom on a 6 GB card for the OS and the driver), or if textures exceed a
  share the owner sets.

---

## 6. Vegetation and environment

**Reuse [src, PR].** The foliage stack: GPU cull, mesh, card and impostor LOD with coverage-preserving
transitions (#1237), density LOD, hierarchical wind, deterministic placement by altitude band, slope,
moisture and exclusion, and stable ids. Atmosphere and weather: `TimeOfDaySystem`, `Ephemeris`,
`WeatherSystem`, cloud noise and cloud shadows, precipitation (emitters and screen space). Snow: a
camera-following R32F snow-depth clipmap with displacement (`SnowAccumulationSystem.h:21`) and ejecta.

**Confirmed limitations.**
- **Forest cost [PR, #1391 on an RTX 4090]:** 7.3–19.5 ms per 1080p frame with CSM, of which shadow
  casters are 4.3–10.4 ms; a whole-layer rebuild was 1–2 s (#1582, since closed). The fixtures are
  close-range scenes, not a strategy view, so they bound the problem rather than predict it.
- **#1840 [PR #1883]:** after the prepass fix, GL foliage still costs 2.2–2.9× Vulkan, from per-vertex
  work in the GL draw path. **Its importance depends on finding 1:** if KESTREL ships on OpenGL on the
  target class, it is game-critical; if Vulkan is available there, it is maintenance.
- **#1911:** a new view's foliage cull starts at a 1,024-entry floor and under-estimates, so about 28
  frames per capture draw foliage short and plants pop in at every camera change. A strategy camera
  pans, zooms and jumps all the time.
- **Snow cover is camera-local.** The clipmap follows the camera, so a whole-mountain snow line needs a
  far-field map fed by the snowpack. #1736 owns that.
- **Shadows at strategy distance**: CSM is the default; VSM for foliage was fixed (#1580), but VSM is
  off by default. The distance at which trees stop casting into the cascades is the main lever, and it
  belongs in the presets (#1758).

**Ownership.** #1734 (far forest and erase), #1736 (seasonal look and far-field snow), #1735/#1737
(climate, snowpack), #1758 (presets), #1840 and #1911 (open defects, not in the milestone).

**Measurements.** Forest at the five strategy poses on the RX 5600 XT with its own arm (NoForest), split
into cull, draw, prepass and shadow casters; overflow counts at camera cuts; the effect of a
caster-distance cut-off on both cost and the look.

**Classification.** #1734 is game-critical (owned). #1911 is a game-visible defect, recommended for the
maintenance share now. #1840 is conditional on the backend decision. Seasonal look is owned (#1736).

**Proposed tracker changes.**
- **#1911:** pick it in the maintenance share now. Its fix sits on the forest path every KESTREL view
  uses. No milestone change.
- **#1734 amendment:** acceptance adds "no foliage overflow frames across a scripted strategy-camera
  sequence of cuts and zooms" and states that its 2.5 ms includes shadow casters.
- **#1840:** after the backend decision, either add it to the milestone as a prerequisite of #1734 (GL
  ship) or leave it as maintenance (Vulkan ship).

---

## 7. Runtime UI and development tooling

**Reuse [src].** Entity-based runtime UI (`UICanvasComponent`, anchored rect transforms, panels, images
with 9-slice, text, progress bars, buttons, sliders, dropdowns, input fields, scroll views, grid layout,
world anchors) with layout, input and gamepad/keyboard navigation systems
([ui-system.md](../guides/ui-system.md)); C# and Lua bindings. Localization: string tables, CSV
import, a formatter and a lint (`Localization/`). 169 MCP tools; `oloctl`; prefabs with overrides.

**Confirmed limitations [src, tracker].**
- **No data binding.** #457 asked for "widget event callbacks / data binding" and was closed on the
  navigation work alone (its last comment). Every changing value is written by script, per frame or by
  hand.
- **No virtualised list or table.** One entity per widget means a 200-row guest or finance table is
  200 or more entities rebuilt by script.
- **No chart, graph or tooltip widget, and no theme or style asset.** Colours live on each component.
- **Game-state tooling.** MCP covers the editor, scene, renderer and assets. Inspecting simulation state
  (a guest by id, the ledger, the digest) belongs to the native module and the headless runner (#1731,
  #1848). #1132 (headless automation host) is design-first and not needed by the slice.

**What would most reduce management-gameplay effort.** A small engine data layer under the existing
widgets:
1. **Binding**: a widget property bound to a named value source (a C# property or a native accessor
   from the module), updated on change, with formatting through the existing `TextFormatter` and string
   tables.
2. **A virtualised table and list**: rows recycled from a data source, sortable columns, built on the
   existing scroll view.
3. **Charts**: a line and bar chart for finance and flow history (#1751, #1861).
4. **A tooltip and a theme asset**: one style per game, referenced by widgets.

That is ADR 0027 §3's "runtime UI capabilities (binding, tables, theming)" verbatim, which is engine
work.

**Ownership.** #1753 lists these needs inside an effort-3 HUD issue. #1754 owns build menus and the
terrain overlay layer. #1861 owns the flow overlay and the queue panel. #1751 owns finance data.

**Measurements.** UI CPU and GPU cost with three panels open (already #1753's 0.5 ms criterion), plus a
200-row table scrolling and updating at 1 Hz.

**Classification.** Game-critical by CP2/CP3: the finance screen and the queue panel are data screens.
The HUD (#1753) can start on today's widgets.

**Proposed tracker changes.**
- **New, engine, milestone (owner approval required):** *Runtime UI data layer: binding, virtualised
  table, line and bar chart, tooltip and theme asset*. Effort 5. Blocks #1861 and #1866 (the CP2
  finance screen). Does not block #1753.
- **#1753 amendment:** the engine part moves to the new issue; #1753 keeps the HUD, panels and
  notifications on current widgets and adopts the new layer when it lands.

---

## 8. Representative benchmark (coordinated with #1757)

**Reuse [src].** `BenchmarkManifest` and `BenchmarkCapture`, the manifest directory
`OloEditor/assets/benchmark/manifests/`, `olo_benchmark_capture`, `scripts/perf/acceptance-benchmark.py`,
the controlled-performance protocol ([controlled-performance.md](../guides/controlled-performance.md)),
the self-hosted RX 5600 XT job with its crowd benchmark (`gpu-conformance-amd.yml`,
`scripts/perf/capture-amd-crowd.sh`), and `KestrelProject/Assets/Scenes/KestrelCrowd.olo`.

**Confirmed constraints [src].**
- The RX 5600 XT runner is Linux with Mesa `radeonsi` (`gpu-conformance-amd.yml:199`). The Vulkan
  backend cannot run there (`:835-839`), so it measures OpenGL only, and with a driver KESTREL does not
  ship on (Windows).
- #1926: that workflow has been red on two scheduled runs in a row. The benchmark depends on it.

**Proposed scene: `KestrelStress`** (KESTREL content under `KestrelProject/Assets/Scenes/`; no engine
code beyond what the items above add):

| Layer | Content | Switch (arm) |
|---|---|---|
| Terrain | synthetic 10 km mountain (AUD-28), replaced by the #1732 import when it lands | — |
| Forest | spruce, larch and pine belt to a tree line, from foliage rules | NoForest |
| Crowd | 20,000 members following precomputed piste polylines with a seeded phase: a **synthetic mover, no simulation**; ladder 5k to 200k | NoCrowd, ladder |
| Lifts | 10 lines with towers and moving carriers (stand-ins until the pilot) | NoLifts |
| Buildings | 40–200 hut instances (stand-in, then the pilot) | NoBuildings |
| Weather | snowfall on, clouds, snow clipmap | NoWeather |
| UI | HUD plus three open panels | NoUI |

**Poses and sequences.** #1733's five strategy poses; the busiest lift station close up; the full
mountain; a scripted zoom from 50 m to 8 km; a cut sequence across five poses (#1911-type pops).

**Metrics.** #1757's list (p50, p95, p99 frame time, CPU and GPU per system, peak VRAM and RAM by
category), plus crowd CPU submission and upload bytes per ladder rung, foliage overflow counts, and the
backend actually running. Each arm's difference against the full scene attributes cost per system,
matching the existing NoFoliage convention.

**Where it runs.**
- RX 5600 XT (Linux, OpenGL): the target-class GPU, every run.
- The reference RTX 4090 (Windows, OpenGL and Vulkan): like-for-like trend rows.
- **A Windows target-class host (GTX 1660 or RX 5600 on Windows drivers), if the owner can provide
  one**: the only way to measure the shipping driver and to answer finding 1. Without it, the backend
  question rests on a capability report gathered from the driver's published extension list.

**Classification.** Game-critical, now; it is #1757's scene.

**Proposed tracker changes.**
- **#1757 amendment:** the scene composition and arms above; the synthetic mover with the population
  ladder; record the backend; run the engine's Vulkan capability report on every available
  target-class Windows driver and record the result. (A separate issue would duplicate #1757.)
- **#1926:** the red AMD workflow is on #1757's path, so it should be fixed in the stabilization share
  before #1757 relies on it.

---

## 9. Recommended engine priorities

| Priority | Work | Class | Issue | When |
|---|---|---|---|---|
| 1 | KESTREL stress scene, synthetic crowd ladder, backend capability check | game-critical | #1757 (amend), #1926 | now |
| 2 | Ship-backend decision for the target class | game-critical (owner decision) | from #1757's report | after 1 |
| 3 | Compact crowd member stream, GPU transforms, sub-pixel density tier | game-critical | **new** | after 1's ladder; before #1869 |
| 4 | Runtime UI data layer | game-critical by CP2 | **new**; #1753 amended | before #1866 |
| 5 | Terrain far field, resolution, CPU-authoritative edit deltas | game-critical | #1733, #1855, #1742 (amend) | as ranked |
| 6 | Far forest; foliage cull sizing at camera cuts | game-critical; maintenance | #1734 (amend), #1911 | #1911 now; #1734 as ranked |
| 7 | Art pipeline pilot (ropeway, hut, skier), licence register, per-submesh auto-LOD | parallel now; art is critical for CP6 | **new** (art), **new** bug, #1748, #1868 | now, alongside gameplay |
| — | GL foliage residual | conditional | #1840 | after 2 |
| — | Vulkan temporal upscaling | conditional | #1798 | only if Vulkan ships; otherwise GL FSR2 exists |
| — | Texture-mip streaming, content memory admission | by measurement | #434 | only on #1757's trigger |
| — | Shared derived cache, prefab variants, convex decomposition | optional | none | only if measured |
| — | Virtual geometry family | optional research | #654, #1143, #1152–#1155, #1049, #1525 | hut experiment only |

Against the policy's split (about 70 % KESTREL and its engine work, 20 % maintenance, up to 10 %
research), items 1–7 fall in the 70 %, #1911 and #1926 in the 20 %, and the hut VG experiment is the
only research.

---

## 10. Owner decisions needed

1. **Approve or reject the three proposed milestone issues**: the crowd member stream (§4), the runtime
   UI data layer (§7) and production art for lifts, stations and buildings (§2). The policy admits
   milestone work only with your approval.
2. **The ship backend**, once #1757 reports capability on target-class Windows drivers. If Vulkan is
   not available there, OpenGL is the KESTREL backend on the target class, #1840 enters the milestone
   and #1798 leaves the KESTREL path.
3. **A Windows target-class measurement host**: whether you can provide a GTX 1660 or RX 5600 machine on
   Windows, even for occasional runs. Otherwise the Linux Mesa runner stays the proxy and the backend
   check rests on published driver data.
4. **The #434 trigger value** (5.0 GB peak VRAM at the default preset is the proposal).

## 11. Not recommended

- Promoting any #654 child into the milestone, including #1143: no KESTREL workload needs it at
  strategy distances, and the hut experiment is enough to confirm that.
- Skinned virtual geometry for crowds, and any simulation LOD by camera distance (G-17 forbids the
  latter).
- A general engine data-binding framework beyond what the four UI pieces need.
- Texture-mip streaming before a measurement shows VRAM pressure.
- A new benchmark framework: #1757 extends the existing manifests and scripts.

## 12. Limits of this review

- No build, run or new measurement was made. Cost statements come from merged PRs and committed
  analyses on the named hardware; everything about 20,000 members and the strategy view is unmeasured.
- Whether Windows GTX 1660 and RX 5600 drivers expose `VK_EXT_descriptor_heap` was not checked against
  vendor data. The recent AMD workflow logs did not contain the engine's capability report.
- How the glTF importer maps multi-primitive models to submeshes was not traced. The pilot must confirm
  whether the auto-LOD limit applies to typical KESTREL buildings.
- Skier pixel sizes assume a 60° vertical field of view at 1080p.

## 13. Owner decisions and tracker changes (2026-12-02)

| Decision | Applied |
|---|---|
| All three proposed issues go into the milestone | **#1928** crowd member stream (blocked by #1757, blocks #1869); **#1929** runtime UI data layer (blocks #1861, #1866); **#1930** production art and pipeline pilot (blocked by #1927, blocks #1869). Each is on a north-star critical-path line. |
| The ship backend is decided after #1757 reports target-class driver capability | #1757 amended; comments on #1840 and #1798 state their conditional relevance. |
| A Windows target-class **playtest** PC, not a test host (revised the same day; it replaces "no Windows host"): GTX 1660 SUPER, Ryzen 5 3600, 8 GB RAM, Windows 10 | #1757 amended (b): one-off `vulkaninfo` / capability check for the NVIDIA backend question and occasional benchmark-mode runs, compared with the RX 5600 XT runner, which stays the controlled proxy. #1846 amended (b): a per-session performance report and a benchmark mode in the package. #1852 and #1854 amended (b): the report as an optional diagnostics attachment and a candidate telemetry category. Its numbers are observed, never a PR gate; its 8 GB RAM makes it a below-spec data point. |
| #434 trigger: 5.0 GB peak VRAM at the default preset | #1757 amended; comment on #434. |
| #1911 blocks #1734, picked as maintenance | Edge #1734 ← #1911; #1734 amended (no overflow frames on cuts; 2.5 ms includes shadow casters). |
| #1926 first | Labelled `priority: urgent`. `stabilization_priority` in the policy is read only before `game_led_from` (`issue_scores.py:1360`), so it no longer applies after 2026-12-02. |
| Auto-LOD fix as its own bug | **#1927**, outside the milestone, blocks #1930. |
| VG: experiment and comments | The hut comparison is an optional part of #1930; comments on #654, #1143 and #1154. The family stays in `optional_rendering`. |

Amendment sections dated 2026-12-02 were added to #1733, #1734, #1742, #1744, #1748, #1753, #1757, #1855,
#1863 and #1868, carrying the §3–§8 proposals. Every new edge is reciprocal.
