# Asset import: the interchange abstraction + OpenUSD / Alembic / MaterialX vendoring (#655)

How the USD / Alembic / MaterialX / glTF-export import breadth (issue #655) is wired, and every
non-obvious gotcha hit vendoring these three heavyweight VFX libraries into the static-everything,
FetchContent build. Read before touching `OloEngine/src/OloEngine/Asset/Interchange/` or the vendor
CMake for these deps.

## The interchange seam (Tier 2 abstraction)

Import no longer hard-codes Assimp. `MeshSourceSerializer::TryLoadData` dispatches through a
**`MeshImporterRegistry`** (`Asset/Interchange/MeshImporterRegistry.h`) keyed by lower-cased file
extension, and **no catch-all**: an unregistered extension fails by name, listing the supported ones.

- `AssimpMeshImporter` claims fbx/gltf/glb/obj/dae/vrm/ply — it just wraps the existing `Model` +
  `CreateCombinedMeshSource` path, so FBX/glTF/OBJ/DAE/VRM/PLY are byte-for-byte unchanged (including
  the `.omesh` geometry cache). Assimp is built with only those importers
  ([assimp-importers.cmake](../../cmake/triplets/shared/assimp-importers.cmake)); the registry used to
  hand every unknown extension to Assimp, whose signature probe then reached importers the engine
  never meant to open (#1917). `SetFallback` remains for a game or plugin that opts in.
- `UsdMeshImporter` / `AlembicMeshImporter` claim their own extensions, compiled in only under
  `OLO_WITH_USD` / `OLO_WITH_ALEMBIC`.
- Every importer returns a `Ref<MeshSource>` **without** calling `Build()` (the serializer builds;
  the headless/asset-pack path must not) and sets `SetPreOptimized(true)` when the combined buffer is
  already meshopt-shaped, exactly like `Model::CreateCombinedMeshSource`.

Export is a **separate axis**: `MeshExporterRegistry` + `AssimpMeshExporter` (glTF/glb via the
already-vendored assimp `Exporter`, format ids `gltf2`/`glb2` — **no new dependency**). Assimp's
exporters are ON by default in this repo's config (nothing sets `ASSIMP_NO_EXPORT`).

Extensions register in `AssetExtensions.cpp` gated on the `OLO_WITH_*` PUBLIC compile definitions, so
an unbuilt format never mis-maps (`.abc`/`.usd*` → MeshSource, `.mtlx` → Material). `.mtlx` is routed
inside `MaterialAssetSerializer::TryLoadData` (it's XML, not the engine's YAML material format).

## OpenUSD — the big one (`OLO_WITH_USD`, **default ON**, config-matched auto-build)

USD import is **on by default** (matching UE5's USD-by-default posture). `cmake/vendor/OpenUSD.cmake`
builds static-monolithic OpenUSD **from source** via `ExternalProject_Add`, ONCE, into a per-user
cache keyed on the USD tag and the oneTBB version (`$LOCALAPPDATA/OloEngine/usd-<sha8>-tbb<major.minor>`
on Windows). To dodge the Windows CRT trap (USD returns `std::string` — a cross-CRT free crashes),
**both Debug and Release are built** into per-config prefixes (`install/Debug`, `install/Release`);
the engine links the CRT-matching one via a `$<CONFIG>` genexpr (Debug engine → Debug USD;
Release/RelWithDebInfo/MinSizeRel → Release USD). First build ≈ 30–45 min + ~10 GB; later builds
are machine-wide cache hits. **CI that doesn't need USD sets `-DOLO_WITH_USD=OFF`**, and today every
CI job does, so a USD change is verified on a local tree only.

**One oneTBB, vcpkg's (#1575).** USD compiles against vcpkg's oneTBB and the engine links
`TBB::tbb`; how, the guard that keeps a second one out, and how the USD build gets its compiler and
job count, the shared cache and the `/WHOLEARCHIVE` link are in [openusd-build-and-link.md](openusd-build-and-link.md).

**Do NOT vendor OpenUSD via FetchContent `add_subdirectory`.** USD's CMake is install-centric: the
runtime `plugInfo.json` resource tree it needs to open *even a plain `.usda`* is produced by the
**install step**, and its `pxr_*` macros pollute the parent project — hence ExternalProject
(build + install out-of-tree), not a subproject.

The ExternalProject mirrors this standalone recipe. oneTBB is USD's one mandatory dependency (no
Boost/Imath/zlib for core USD), and it comes from vcpkg:

```cmake
# OpenUSD static monolithic (usd_m), headless, data-import only
ExternalProject_Add(openusd GIT_REPOSITORY .../OpenUSD.git GIT_TAG v25.11 GIT_SHALLOW TRUE
  CMAKE_ARGS -DCMAKE_INSTALL_PREFIX=<prefix> -DTBB_DIR=<vcpkg_installed>/<triplet>/share/tbb
    -DPXR_FIND_TBB_IN_CONFIG=ON
    -DBUILD_SHARED_LIBS=OFF -DPXR_BUILD_MONOLITHIC=ON -DPXR_ENABLE_PYTHON_SUPPORT=OFF
    -DPXR_BUILD_IMAGING=OFF -DPXR_BUILD_USD_IMAGING=OFF -DPXR_BUILD_USDVIEW=OFF
    -DPXR_BUILD_TESTS=OFF -DPXR_BUILD_EXAMPLES=OFF -DPXR_BUILD_TUTORIALS=OFF
    -DPXR_BUILD_DOCUMENTATION=OFF -DPXR_BUILD_USD_TOOLS=OFF -DPXR_ENABLE_GL_SUPPORT=OFF
    -DPXR_ENABLE_MATERIALX_SUPPORT=OFF -DPXR_ENABLE_OPENVDB_SUPPORT=OFF -DPXR_ENABLE_OSL_SUPPORT=OFF
    -DPXR_ENABLE_PTEX_SUPPORT=OFF -DPXR_ENABLE_HDF5_SUPPORT=OFF -DPXR_PREFER_SAFETY_OVER_SPEED=ON
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5)
```

### Gotchas that actually bit (all confirmed on VS 18 2026 / MSVC 19.51 / CMake 4.2):

1. **`MAX_PATH` on the clone.** USD (and oneTBB, when it was built here) has deeply-nested files that overflow Windows'
   260-char path limit during `git clone`. `git config --global core.longpaths true` **and** use a
   very short build-tree base path (this build used `D:/ou`), not a deep scratchpad path.
2. **Static-monolithic PDB-install bug.** USD's `cmake/macros/Public.cmake` unconditionally does
   `install(FILES $<TARGET_PDB_FILE:usd_m>)` on WIN32, but `usd_m` is a **static** archive (no linker
   PDB) → generate-time error *"TARGET_PDB_FILE is allowed only for targets with linker created
   artifacts"*. Patch the guard to `if(WIN32 AND BUILD_SHARED_LIBS)` (an ExternalProject `PATCH_COMMAND`
   for the committed superbuild). Without it the static build never generates.
3. **No build-time Python needed.** Schema `.cpp` are pre-generated and checked in; with
   `PXR_ENABLE_PYTHON_SUPPORT=OFF` the build logs *"Skipping building usdGenSchema, Python modules
   required"* and compiles fine. Boost is gone from core USD since v24.11.
4. **The static-plugin runtime trap.** `.usda`/`.usdc`/`.usdz` are **plugin-registered**, so even a
   static monolithic build needs the installed `lib/usd/**/plugInfo.json` tree at runtime AND the
   objects force-linked. `UsdMeshImporter` calls `PlugRegistry::RegisterPlugins` on
   `OLO_USD_PLUGIN_PATH` (env, for the headless smoke test) or `<exe>/usd` (the tree CMake stages next
   to the editor). The engine link force-links the archive with `/WHOLEARCHIVE:` or the Sdf/schema
   static-init registrations are dropped and `UsdStage::Open` returns null. Pass it the **full
   path**, not the bare `usd_m` — see gotcha 7.
5. **Cost.** `usd_m.lib` ≈ **2.1 GB** Release / **2.4 GB** Debug (static archive — dead-stripped at
   the final exe link). Cold build ≈ 8–15 min per config. Config-matched builds both.
6. **oneTBB static-Debug teardown assert.** See
   [openusd-build-and-link.md](openusd-build-and-link.md) section 3.
7. **`/WHOLEARCHIVE:` needs a FULL PATH.** See
   [openusd-build-and-link.md](openusd-build-and-link.md) section 6.
8. **On Windows USD is built by MSVC's `cl`.** See
   [openusd-build-and-link.md](openusd-build-and-link.md) section 4.

Silent-correctness handling in `UsdMeshImporter`: stage up-axis (Z-up → -90° X rotation),
`metersPerUnit` scale, `orientation` (leftHanded → reversed winding), primvar interpolation
(constant/uniform/vertex/faceVarying) indexing incl. indexed primvars, `st` V-flip to the glTF
top-left convention. First slice: static mesh, one submesh per mesh prim (GeomSubset per-face-group
materials, skinning, point instancers, usdz-embedded textures are follow-ups).

## Alembic (`OLO_WITH_ALEMBIC`, default ON, FetchContent + Imath)

FetchContent Imath **before** Alembic so Alembic's `IF(TARGET Imath::Imath)` short-circuits its
`find_package(Imath)`. Ogawa-only (`USE_HDF5=OFF`), static, no Boost. Two gotchas:

1. **`IMATH_INSTALL` must be ON.** Alembic's `lib/Alembic/CMakeLists.txt` does an *unconditional*
   `export(TARGETS Alembic)` + `install(EXPORT AlembicTargets)`, both referencing `Imath::Imath`; with
   `IMATH_INSTALL OFF` Imath is in no export set → *"requires target Imath that is not in any export
   set"* at generate. Export sets are only **validated** at generate and only **executed** on
   `cmake --install` (which this repo never runs), so `IMATH_INSTALL ON` is validation-only — nothing
   is actually installed. `CMAKE_SKIP_INSTALL_RULES` does **not** fix this (it doesn't affect the bare
   `export()`).
2. **`<Imath/half.h>` not found.** The FetchContent'd Imath target only puts `src/Imath` on the include
   path (so a flat `<half.h>` resolves), but Alembic includes `<Imath/half.h>` and bakes the
   `${Imath_INCLUDE_DIRS}` *variable* (unset without find_package) into its PUBLIC includes. Split the
   MakeAvailable and set `Imath_INCLUDE_DIRS = $<BUILD_INTERFACE:${imath_SOURCE_DIR}/src>` between
   them. **Must** be wrapped in `$<BUILD_INTERFACE:>` — a bare absolute source path in a PUBLIC
   `INTERFACE_INCLUDE_DIRECTORIES` is a CMake policy error.

`AlembicMeshImporter` reads IPolyMesh/ISubD rest pose only (multi-sample animation logged as a
follow-up). All transform math stays in Imath `M44d` (row-vector) to sidestep the glm column-vector
mismatch. Handles facevarying-vs-vertex normal/UV indexing (the classic Alembic bug), geometric-normal
fallback (Newell), and V-flip. Alembic carries no PBR material → one engine-default per import.

## MaterialX (`OLO_WITH_MATERIALX`, default ON, FetchContent)

Clean static `add_subdirectory`; link **MaterialXCore + MaterialXFormat** only. The trap is that
`MATERIALX_BUILD_RENDER` and every `MATERIALX_BUILD_GEN_*` (incl. the newer `_GEN_SLANG`) default
**ON** — turn them all OFF or you drag in the whole shader-gen stack. PugiXML is bundled into
MaterialXFormat; the feared double-pugixml LNK2005 with assimp's bundled copy **did not occur** in
this repo's static link (watch for it on a toolchain bump). Reading authored input values needs **no**
stdlib `libraries/` tree at runtime.

`MaterialXMaterialReader` maps `standard_surface` / `UsdPreviewSurface` / `gltf_pbr` (branches on
`node->getCategory()` — the input names differ: `base_color`/`metalness`/`specular_roughness` vs
`diffuseColor`/`metallic`/`roughness`) to the PBR factors. Textures are resolved + logged; wiring them
through the asset manager (needs GL) is a follow-up. The mapper is a free function so a future
USD-with-MaterialX path can reuse it.
