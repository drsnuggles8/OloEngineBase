# KESTREL art pipeline: generator to validated asset

Issue [#1930](https://github.com/drsnuggles8/OloEngineBase/issues/1930). Every KESTREL model goes
the same way: a headless Blender generator writes it, the shared material library textures it,
saved import settings shape its LOD chain, and a headless validator refuses it if it breaks a
rule. The engine owns the validator; the game owns the generators, the library, the rules and
the licence register ([ADR 0027](../adr/0027-kestrel-lives-in-the-engine-repo-as-a-second-project.md)).

What has to be made is in the [asset catalogue](../../OloEditor/KestrelProject/docs/content/asset-catalogue.md); how good it has
to be, with three reference assets and the budgets' reasons, in the
[quality standard](../../OloEditor/KestrelProject/docs/content/asset-quality-standard.md) (#2147).

| step | where | what |
|---|---|---|
| generate | `OloEditor/KestrelProject/Assets/Models/<Kind>/<Name>/build_<name>.py` | Blender in background mode; imports the shared helpers |
| shared helpers | `OloEditor/KestrelProject/Tools/ArtPipeline/` | `kestrel_art` (builder, export, report), `kestrel_publish` (staged publish with rollback), part kits, `preview.py` |
| material library | `Tools/ArtPipeline/kestrel_materials.py` → `Assets/Materials/Library/` | seeded tiling PBR sets, each with its import settings |
| scan-based sets | `Tools/ArtPipeline/kestrel_scans.py`, `build_scans.py` → the same folder | tiles and trim sheets composed from CC0 scans; what new assets use |
| slope sheets | `Tools/ArtPipeline/kestrel_slope_sheets.py`, `build_slope_sheets.py` → the same folder | TrimSlope, TrimSigns, TrimBoards, TrimProps, TrimMachine; importing the module adds them to `TRIMS` and the library |
| UI materials, fonts | `Tools/ArtPipeline/build_ui_textures.py`, `build_fonts.py` → `Assets/Materials/UI/`, `OloEditor/assets/fonts/` | what the HUD themes are made of and lettered in ([kestrel-game-ui.md](kestrel-game-ui.md#style-and-layout)) |
| part kits | `kestrel_alpine_kit.py`, `kestrel_lift_kit.py`, `kestrel_ski_kit.py` | walls, roofs, joinery, snow; towers, sheaves, bullwheels, chairs; skis, bindings, poles |
| vehicles | `kestrel_shell.py`, `kestrel_vehicle_kit.py`, `kestrel_load_kit.py`, `kestrel_vehicle_sheets.py`, `build_vehicle_sheets.py` | smooth bodies cut into panels, with exact normals; wheels, lamps, glass, seats, snow; boards, barrels, crates, churns, sacks, chains; paints that share one mesh ([Vehicles/README.md](../../OloEditor/KestrelProject/Assets/Models/Vehicles/README.md)) |
| more kits | `kestrel_platter_kit.py` (the platter lift's pole, brackets and hut), `kestrel_village_kit.py`, `kestrel_station_kit.py`, `kestrel_slope_kit.py`, `kestrel_machine_kit.py`, `kestrel_prop_kit.py` | village buildings; lift halls, drives, tension gear; poles, planks, signs, flags, snow on the ground; valves and hoses; canvas, porcelain, horns |
| import settings | `<map>.png.oloimport`, `<model>.gltf.oloimport` | BC7/BC5 and colour space per map; auto-LOD settings per model |
| validate | `OloEngine/src/OloEngine/Asset/Validation/` | `AssetValidation::Validate` against `Tools/ArtPipeline/ArtPipeline.yaml` |
| capture | `KestrelArtCaptureEvidenceTest`, `contact_sheet.py` | close-up, turntable and strategy-distance frames on both backends, laid out per part |
| licence | `Assets/Credits/Credits.yaml` | the register; pre-commit `kestrel-licence-register` |

## Adding an asset

1. Write `Assets/Models/<Kind>/<Name>/build_<name>.py`. Build parts with `kestrel_art.Builder` in
   engine space: metres, +Y up, origin at the pivot. Use library materials by name
   (`kestrel_materials.LIBRARY`); never invent a texture beside the model. New assets use
   `Builder(finish=True)` (rounded shading on chamfers), the part kits and the
   [trim sheets](#trim-sheets). Finish with `art.run(__file__, {"<Part>": builder, ...})`.
   While you write it, [`dry/dry_run.py`](../../OloEditor/KestrelProject/Tools/ArtPipeline/dry/README.md) builds and draws a part in seconds without Blender. It
   shows wrong proportions and, in magenta, walls that face the wrong way. `dry/touching.py` tells whether a moving part passes through anything.
2. Run it with Blender 5.3 (the Steam install on the dev box):

   ```powershell
   blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_<name>.py
   ```

   It stages every part, prints the budget report, and publishes `<Part>.gltf`, `.bin` and
   `.gltf.oloimport` next to the generator in one transaction. Generators are deterministic: a
   rerun without changes publishes nothing. A closed shell that faces inwards stops the build: Blender
   lights both sides and hides the fault, but in the engine the part turns into a mirror. Two more things stop it:
   - more than 1 % of what one sees of the part are **backs of faces**, which the game leaves out and Blender draws
     (half of every iron roof was missing that way, #2147). `Builder.lathe` cannot know which side of an open surface is its
     outside; importing `kestrel_slope_kit` gives it a rule, and `kestrel_prop_kit.spun(..., inside=True)` is for a lampshade's white side;
   - something stands in a space that `Builder.approach` keeps clear, in front of a door, gate, steps, counter or bench. The
     kits' doors, gates, steps and benches claim that space themselves; a counter needs its own call.
3. Write `<Name>.oloassetspec` beside it: one entry per part with its `Kind`, its `Size` (the
   bounding box in metres, its height counted from the ground up) and, for a part that stands on the ground, its `Footprint`
   `[x0, z0, x1, z1]` (the ground rectangle in its own space that placement reserves). A
   building's Size is its `Buildings.olocontent` Size, and its Footprint is ±Size/2 in x and z.
   Add two or three `CloseUps`, camera positions `[ex, ey, ez, tx, ty, tz, fov]` in the part's own
   space, where the detail has to hold up, a `Reference` photograph and `Notes` (what is good, what
   is not there yet, how long it took); `MoreReferences` lists further photographs. The captures and the contact sheet read
   these; the validator ignores them. A sign that the game writes on lists its `TextFields`
   ([the keys](../../OloEditor/KestrelProject/Assets/Models/Piste/ArrowBoard/README.md#text-fields)).
   Add a register entry for the new asset folder (see [the licence register](#the-licence-register)).
4. Validate: `OloEngine-Tests --gtest_filter=KestrelArtPipeline*` (headless, about a second per
   asset). For the look, `Tools/ArtPipeline/preview.py` renders a Blender preview (`--shot=` takes a
   close-up's seven numbers) with Cycles on the processor, so it needs no GPU claim. Give Blender `-t 12` to leave
   cores to other sessions; the tools themselves run below normal priority (`kestrel_process.py`). `preview_line.py` sets a whole lift on a slope, with ropes, poles and riders. For the pictures that get approved, one command validates, captures on
   both backends and lays out a contact sheet per part in `OloEditor/assets/tests/visual/sheets/`:

   ```powershell
   python OloEditor/KestrelProject/Tools/ArtPipeline/contact_sheet.py --capture `
     OloEditor/KestrelProject/Assets/Models/Props/SkiRack/SkiRack.oloassetspec
   ```

   The captures are `KestrelArt/KestrelArtCaptureEvidence.*`; they need a GPU
   ([claim it](../process/task-loop.md#2c-claim-the-gpu-box-before-you-measure-on-it)). A part that hangs
   from its pivot, such as a chair, is drawn with the snow 1.2 m below its lowest point. The full test output
   stays beside the PNGs in `kestrel-art-validator.log` and `kestrel-art-captures-{gl,vulkan}.log`.
   A new model also gets a line in `KestrelArtPackDeliveryTest.cpp`, which proves that its maps reach
   the asset pack.

   The sheets' light is flat. To see a model in the game beside the same picture in Blender, with numbers, use
   `pairs.py` ([guide](kestrel-blender-pairs.md)). To see the reference assets in the game's own valley, sun and sky,
   run `Kestrel-Tests --gtest_filter=KestrelReferenceAssetsInGame.*` with `OLO_KESTREL_INGAME=vulkan` or
   `gl`; it also shows the offices and a second lift, built by the game, on a slope.
   `OLO_KESTREL_INGAME_LIFT=rope_tow`, `t_bar` or `double_chair` shows lifts of that type instead. `KestrelVillageInGame.*`, with the same variable and in a process of its own, puts
   ski school, Gasthof, church and farmhouses there under snow. `KestrelSlopesInGame.*` takes
   terrace, signs, groomer and snow gun with the cameras of their Blender pictures, or with
   `OLO_KESTREL_INGAME_SCENE=rope_tow`, `t_bar`, `single_chair` or `double_chair` that lift with its station models. The PNGs go to `OloEditor/assets/tests/visual/ingame/`.
   The markers, signposts and ropes that the game places and writes on:
   `Kestrel-Tests --gtest_filter=KestrelPisteSignsEvidence.*` with `OLO_KESTREL_SIGNS=vulkan` or `gl`, into
   `OloEditor/assets/tests/visual/signs/`. `OLO_KESTREL_SIGNS_COST=1` measures a
   thousand markers and 60 signposts instead, with and without all work for signs.
   The road, the coaches, the village and the people between them and the lifts (#2209):
   `KestrelArrivalEvidence.*` with `OLO_KESTREL_ARRIVAL=vulkan` or `gl`, into `OloEditor/assets/tests/visual/arrival/`;
   `OLO_KESTREL_ARRIVAL_FILM=morning`, `afternoon` or `gathering` writes the frames of a film of one coach instead.
5. Register the new models, the pictures they name, the library maps, the road's sheets and the maps of the start valley, or a packed game finds the pictures only on the PC that packed it. A new file's handle comes from its path, so two branches give it the same one.
   Git cannot merge the registry: take one side and join the other with `--merge`.

   ```powershell
   python OloEditor/KestrelProject/Tools/ArtPipeline/register_assets.py
   ```

   A building gets its model handle in `Buildings.olocontent` (`Mesh:`, and `SnowMesh:` for the one with snow on its roof).

A model that is not generated (a scan, a purchased model) skips step 1 and needs a register
entry and a `NOTICE` before it is committed.

**Trees, rock and ground** (#2166) are built by their own scripts: `kestrel_needles.py` and `kestrel_conifer.py` (trees, no
Blender), `Assets/Models/Rock/Crag/build_crag.py` and `build_rocks.py` (rock) and `build_ground.py` (snow-free ground layers and rock sheets). Scans are
fetched into a cache outside the repository and checked against `nature_pins.json`. `preview_nature.py` renders them at eye
height on the CPU, and `KestrelEnvironmentInGame` (Kestrel-Tests, `OLO_KESTREL_ENVIRONMENT=vulkan` or `gl`) photographs them in
the start valley. What they must look like: [environment quality
standard](../../OloEditor/KestrelProject/docs/content/environment-quality-standard.md).

## What the validator checks

`AssetValidation::Validate` imports each part through the engine's own importer, so it checks
what the engine sees. Each check fails with the file, the measured value and the limit.

- **Scale and up axis.** The bounding box matches the spec's `Size` within 10 % plus 5 cm (a part
  that stands on the ground is measured from the ground up, without its foundation), its
  height is in the kind's range, and no glTF node carries an unapplied scale, whether as TRS
  `scale` or inside a `matrix`, and no node matrix mirrors (negative determinant). A centimetre
  export or a Z-up export fails. A skinned mesh is measured in its bind pose, which ignores node
  transforms, so the node checks are what catch a scaled skeleton or a Z-up rig turned upright
  above its skeleton: in a skinned file no non-joint node (a wrapper, the armature, the mesh
  node) and no skeleton root may rotate; joints below the root keep their bind-pose rotations.
- **Pivot.** `BaseCentre`: origin at the middle of the footprint, base at ground level (a
  footing may go `MaxBelowGround` deeper). `BaseAnchor`: base at ground, origin inside the
  footprint at the point the README names (a station's bullwheel axis). `TopAnchor`: origin at
  the top inside the footprint (a carrier's grip).
- **Footprint.** Every part of a kind with `RequireFootprint` (towers, stations, buildings)
  declares a `Footprint`, and everything of it at or below ground level (y ≤ 0.1 m) lies inside
  that rectangle within 5 cm. The build mode reserves a building's; the lift tool (#1741)
  reserves its type's corridor along the whole line instead, so a lift part's footprint is not
  reserved beyond that corridor until the parts are placed (#1744). These models carry no collider: construction refuses overlaps by footprint
  (`KestrelConstruction`), so the footprint is the only shape to check.
- **Triangles and LODs.** The triangle budget at LOD 0, and at least `MinLodLevels` levels whose
  triangle counts fall and errors rise at every step. Auto-LOD parts are measured with
  `MeshOptimization::BuildAutoLODChain` and the model's saved settings; authored chains (the
  skier) by `SurfaceDeviation` against LOD 0.
- **Textures.** Every map exists, is a power of two no larger than `MaxTextureSize`, has saved
  import settings, and all the part's own maps fit `MaxTextureMiB` (block-compressed, with mips). Maps in the
  shared library (`Library: Root`) count against `Library`'s two limits instead, once for all parts;
  `ValidateLibrary` adds up every map in the folder. A
  map embedded in the model (a `data:` URI, a buffer view, any map inside a `.glb`) fails: it
  can be neither budgeted nor licensed, so store maps as files beside the model.
- **Licence.** Every file the part consists of (descriptor, buffers, maps, import settings, the
  spec) resolves to a register entry whose licence is on the allowlist.

## Budgets

`Tools/ArtPipeline/ArtPipeline.yaml` sets them per kind, sized for the slice's GTX 1660 target
with 20,000 skiers on screen ([north-star.md](../process/north-star.md)):

| kind | LOD 0 triangles | largest own map | own maps | LOD levels | height | pivot |
|---|---:|---:|---:|---:|---|---|
| LiftTower | 12,000 | 1024 | 12 MiB | 3 | 2.5–30 m | BaseCentre |
| LargeLiftTower | 21,000 | 1024 | 12 MiB | 3 | 2.5–30 m | BaseCentre |
| LiftCarrier | 3,000 | 1024 | 12 MiB | 2 | 0.3–4 m | TopAnchor |
| LargeCarrier | 9,000 | 1024 | 12 MiB | 3 | 0.3–5 m | TopAnchor |
| Cabin | 14,000 | 1024 | 12 MiB | 3 | 0.3–5 m | TopAnchor |
| LargeCabin | 16,000 | 1024 | 12 MiB | 3 | 2–6 m | TopAnchor |
| Carriage | 7,000 | 1024 | 8 MiB | 2 | 0.3–1.5 m | BaseAnchor |
| CarpetPiece | 4,500 | 1024 | 8 MiB | 2 | 0.15–0.6 m | BaseAnchor |
| CarpetPart | 2,500 | 1024 | 8 MiB | 2 | 0.01–0.3 m | BaseAnchor |
| LiftStation | 48,000 | 1024 | 24 MiB | 3 | 1.5–16 m | BaseAnchor |
| LargeLiftStation | 56,000 | 1024 | 24 MiB | 3 | 1.5–16 m | BaseAnchor |
| Building | 80,000 | 1024 | 24 MiB | 3 | 0.3–32 m | BaseCentre |
| Prop | 16,000 | 1024 | 8 MiB | 3 | 0.2–6 m | BaseCentre |
| SmallProp | 2,500 | 1024 | 8 MiB | 2 | 0.2–6 m | BaseCentre |
| Car | 36,000 | 1024 | 8 MiB | 3 | 1.2–2 m | BaseCentre |
| HeavyVehicle | 60,000 | 1024 | 8 MiB | 3 | 1.6–3.4 m | BaseCentre |
| VehicleDoor | 1,500 | 1024 | 8 MiB | 1 | 0.8–2.5 m | BaseAnchor |
| VehicleLoad | 8,000 | 1024 | 8 MiB | 2 | 0.2–2.2 m | BaseAnchor |
| Wheel | 8,500 | 1024 | 8 MiB | 2 | 0.2–0.8 m | BaseAnchor |
| Character | 9,000 | 512 | 4 MiB | 3 | 1.5–2.1 m | BaseCentre |
| AnchoredProp | 15,000 | 1024 | 8 MiB | 2 | 0.8–6 m | BaseAnchor |
| Stake | 80 | 1024 | 8 MiB | 1 | 0.8–3 m | BaseAnchor |
| Mast | 9,000 | 1024 | 8 MiB | 2 | 2.5–14 m | BaseAnchor |
| WallProp | 2,500 | 1024 | 8 MiB | 1 | 0.2–1.5 m | BaseAnchor, on the wall's face |
| SignBoard | 600 | 1024 | 8 MiB | 1 | 0.05–0.5 m | BaseAnchor, in the post's middle |
| WireSpan | 1,000 | 1024 | 8 MiB | 1 | 0.1–3 m | BaseAnchor, where the wires leave a pole |
| Vehicle | 60,000 | 1024 | 8 MiB | 3 | 1–4 m | BaseCentre |
| Drag | 14,000 | 1024 | 8 MiB | 3 | 0.2–1 m | BaseAnchor |
| Hose | 5,400 | 1024 | 8 MiB | 2 | 0.05–0.5 m | BaseCentre |
| Tree | 13,000 | 2048 | 12 MiB | 1 (the middle level is its own mesh) | unit height | BaseAnchor |
| Rock | 15,000 | 4096 | 48 MiB, shared by all rock | 3 | 0.8–16 m | BaseAnchor |
| RockFace | 9,000 | 2048 | 12 MiB | 1 | 1.0–4.0 m | BaseAnchor |
| GroundCover | 450 | 256 | 1 MiB | 1 | 0.95–1.05 (unit height) | BaseAnchor |

A `Prop`'s pivot is the middle of all of it, snow and all. Where the pivot has to be the place it stands (a signpost, a flag, a
pair of skis in the snow), the part is an `AnchoredProp`; a `Mast` is the same for what is tall and let 1.3 m into the ground.

Library maps have limits of their own: no map larger than 2048, 288 MiB for the whole folder (287 MiB on 2026-12-27).
Every library map must be in `AssetRegistry.oar`: the packed game finds a map by its asset handle and loads each handle
once, so a second building with the same materials costs no texture memory. In a run from loose files (the editor, the
test binary), models that name one file also share its texture (`Texture2D::CreateShared`), but the maps are uncompressed
there and take three to four times the memory. Judge texture memory in a packed build.

## Trim sheets

A trim sheet is one set of maps that dresses a whole kit: a stack of strips 2 m long that repeat
along U, plus cells used once (a window pane, a sign, a number plate). `kestrel_scans.TRIMS` is the
layout, counted in 1024 units a side. The maps hold `MAP_SCALE` pixels per unit (2: 2048-pixel maps, 1,024
pixels per metre), so a change of map size changes no model. A painter in `kestrel_scans.py` takes its working
size from `Sheet.size(band)` and passes lengths in pixels through `px()`.

A generator names a strip as `TrimLift:green` wherever it would name a material. The
builder maps each face along its longest edge onto the strip at the sheet's own scale,
with a repeatable random offset so neighbours differ; swept and turned parts wrap it. All strips of
a sheet are one material, so a tower or a chair is one draw call, and the lift renderer's
one-material batches can draw it textured. `LiftVisualBenchmark.LiftsDrawTheirTrimSheet`
(Kestrel-Tests, `OLO_LIFT_BENCH=gl` or `vulkan`, `OLO_LIFT_COOKED=1` for the asset pack) checks that in the game:
it draws ten T-bars, single chairs and double chairs with and without the material on every render path, and
saves a close-up of riders on each.

Every triangle needs texture area: one whose corners share a texture line has no gradient, and the
renderer drops its normal map. `KestrelArtPipeline.GeneratedPartsKeepTextureAreaOnTheirTriangles` fails
a part with more than one such triangle in a thousand.

`build_scans.py` composes the sheets and tiles from Poly Haven scans. It downloads each scan once
into a cache outside the repository and refuses a file whose SHA-256 is not the one in
`scan_pins.json`. To add a scan: check that its licence is on the allowlist, use it in
`kestrel_scans.py`, run `build_scans.py --pin` once, and list it in
`Assets/Materials/Library/NOTICE.txt`. `scan()` takes the average lean out of a normal map: a tile cannot lean, and gravel_ground_01
leaned by 28 degrees, so half of all sun directions left the yard dark. Look at the scan at full size first; a thumbnail called
"grey roof" was concrete tiles.

## Auto-LOD on kit-built models

Generated models are built from many closed pieces (logs, stones, shutters, lattice members).
Edge collapse cannot take a closed piece below a tetrahedron, so without help their auto-LOD
chain stopped after a level or two: the hut went 7762 → 5768 triangles and no further. Each
generated model's import settings turn on `PruneIslands`: a step may then remove whole small
pieces, smallest first, with the removal counted in the error. The hut's chain is now
7762 → 3432 → 2016. See `MeshImportSettings.h` and `MeshOptimization::AutoLODSettings`. The
settings ride on the imported `MeshSource` and in the asset pack (v10), so a packaged game builds
the chain the validator measured. Buildings that share a model share one chain
(`KestrelConstruction`'s `AttachSharedLods`).

## The licence register

KESTREL is proprietary, so every file under `OloEditor/KestrelProject/Assets/` must be KESTREL's
own work or third-party content under a licence that permits commercial distribution. The
register is part of `Assets/Credits/Credits.yaml`, the file the playtest Credits page reads, so
the two cannot disagree:

- `Licences:` is the allowlist. Each licence says `Commercial: true` and whether it needs
  `Attribution`. A non-commercial (NC) licence is refused outright, whatever its `Commercial`
  field says; the engine validator applies the same rule.
- `Assets:` maps paths to licences. `Path` is a file or a directory ending in `/`; the longest
  match wins. Third-party entries name the `Notice` file beside the content and, when the
  licence needs attribution, the `Credit`: the Subjects of their `Attributions` entries.
- Every `Attributions` entry must be credited by at least one asset entry.
- `PerAssetRoots: [Models/]`: below it, no catch-all vouches for a file. Each asset folder (or
  file) has its own entry, so a downloaded model dropped into a new folder fails both checks
  until someone registers it under its real licence.
- `PerFileRoots: [Audio/, Materials/]`: a sound is registered file by file, so a downloaded
  recording fails the check until it is. The material library is one flat folder of shared maps, so a
  folder entry would vouch for any texture dropped into it. Every file there has an entry naming
  it, so a new library map from `build_materials.py` needs its entry in the same commit (the hook
  fails the commit until it has one).

`scripts/check_kestrel_licence_register.py` checks the index on every commit that touches the
project's assets (and in CI's pre-commit job), after running its own broken fixtures. The engine
validator reads the same file with the same longest-prefix and per-asset rules.

## An interrupted publish

A publish holds an OS file lock for the whole transaction and any recovery
(`kestrel_publish.publish_lock`: `msvcrt.locking` on Windows, `fcntl.flock` elsewhere, on one
file per destination in the system temp directory). A second generator for the same folder
waits up to two minutes, then stops naming the folder, without touching the first one's files.
The OS drops the lock when its holder dies, however it dies, so a run that gets the lock knows
that a `<asset folder>/.kestrel-publish/` it finds was left by a killed publisher (Blender crash,
a killed process, power loss). It rolls that back first: each file the transaction had replaced
gets its previous copy, a file it had added is deleted, and the run says so on stderr. The unit tests are
`Tools/ArtPipeline/test_kestrel_publish.py` (pre-commit `kestrel-publish-tests`).

## Shared textures and the project root

Models reference library maps as `../../../Materials/Library/<Map>.png`. The engine accepts a
reference whose resolved, canonical path stays inside the model's own folder (the rule before
#1930) or inside the active project's asset directory (`ModelTexturePath::Resolve`).
Build Game stages a referenced map at its normalised project path, so packages keep the library
once, not per model.

## Measured times

Measured on 2026-12-13 on the dev box (Debug editor and test binary, OpenGL):

| loop | time |
|---|---|
| a generator change to a validated asset in the editor | **7 s**: the generator 5 s (Blender start-up 4 s, the build 0.8 s), the editor's hot reload 5 s after the edit, the validator 2 s more |
| cold KESTREL import in a fresh worktree (no `Assets/cache`), the showcase scene with all 22 models | **7 s** from launch to the last model loaded; 5 s warm |
| the material library | 48 s to rebuild the eleven sets there were |

## Where it runs

| check | local | CI |
|---|---|---|
| licence register | pre-commit | the pre-commit job |
| validator and its negative controls | `OloEngine-Tests` | every test job (no GPU needed) |
| captures | `OloEngine-Tests`, both backends | GPU-gated; skipped without a GL 4.6 context |
| generators, scan sets | Blender 5.3 and Python on Windows | not run: CI has no Blender and downloads no scans; determinism is checked locally by rebuilding (`build_scans.py --check`) |
