# vcpkg dependency management

> The rules from this guide, without the stories: [vcpkg-dependency-management.md](vcpkg-dependency-management.md).

How third-party dependencies are resolved since issue #773, what the migration
actually bought, and the traps that cost time — several of which fail **silently**.

Read this before adding, removing, or version-bumping a dependency, and before
touching `vcpkg.json`, `cmake/triplets/`, or `cmake/overlay-ports/`.

## The model in one paragraph

`vcpkg.json` at the repo root declares the dependencies. The CMake presets point
`CMAKE_TOOLCHAIN_FILE` at `$env{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake`,
which installs the manifest into `<binaryDir>/vcpkg_installed/` during the first
`project()` call; `OloEngine/vendor/CMakeLists.txt` then resolves them with
`find_package()`. Ports are built once per (port, feature set, triplet,
toolchain) into a machine-global, ABI-hash-keyed **binary cache**, so the first
worktree to build a given combination populates it and every other worktree
restores prebuilt archives in seconds. A curated list of dependencies is still
fetched in-tree; `OloEngine/vendor/CMakeLists.txt`'s header comment names each
one and why.

## Setup (one time per machine)

```powershell
git clone https://github.com/microsoft/vcpkg D:\vcpkg
D:\vcpkg\bootstrap-vcpkg.bat

setx VCPKG_ROOT D:\vcpkg                                # persists for FUTURE shells only
$env:VCPKG_ROOT = "D:\vcpkg"                            # ...so set it here too, or reopen the shell
setx VCPKG_DEFAULT_BINARY_CACHE D:\vcpkg-binary-cache   # optional; defaults under %LOCALAPPDATA%
```

`VCPKG_ROOT` is the only required variable — every preset reads it. A configure
without it fails at the guard in the root `CMakeLists.txt` with a pointer here,
rather than as a wall of "could not find a package configuration file".

**Do not clone vcpkg shallow if you might ever need a version override.**
A single-commit clone can resolve the pinned `builtin-baseline` (its git-trees
are all reachable from that one commit) but *cannot* resolve an `"overrides"`
entry that holds a port at an older version — the older port's git-tree object
simply is not in the object database. `git fetch --unshallow` if you hit that.

## Trap 1 — `core.fsmonitor` makes vcpkg fail with a file-lock error

Symptom, on every `vcpkg install` in this repo, at whichever port happens to be
checked out first:

```text
error: rename_or_delete("…/buildtrees/versioning_/versions/assimp/<tree>_35780.tmp",
                        "…/buildtrees/versioning_/versions/assimp/<tree>"):
  The process cannot access the file because it is being used by another process.
note: while checking out port assimp with git tree <tree>
```

vcpkg checks each port version out into a `.tmp` directory and then **renames**
it into place. `git config core.fsmonitor true` makes git spawn a
`git fsmonitor--daemon` that watches the worktree and holds open handles inside
it — and on Windows an open handle makes that rename fail. It looks like a vcpkg
bug or antivirus; it is neither, and it reproduces every run.

**Fix:** `git -C $VCPKG_ROOT config core.fsmonitor false`. Nothing about a
read-only registry clone benefits from fsmonitor. `.github/actions/setup-vcpkg`
does this for CI. Note the daemons are *per repository*, so this can also be
triggered by an unrelated repo on the same box: a FetchContent configure that
clones 35 dependencies leaves 35 daemons running.

## Trap 2 — the CRT triplet is `static-md`, not `static`

`cmake/triplets/x64-windows-static-md.cmake` is static libraries against the
**dynamic** CRT. The commonly-cited `x64-windows-static` uses the *static* CRT
and is wrong here: three project settings (`USE_STATIC_MSVC_RUNTIME_LIBRARY
OFF`, `protobuf_MSVC_STATIC_RUNTIME OFF`, `gtest_force_shared_crt ON`) plus
`cmake/CommonProperties.cmake`'s `MSVC_RUNTIME_LIBRARY` all establish the
dynamic CRT.

A CRT mismatch between a vcpkg-built static lib and the engine is **heap
corruption across a library boundary at runtime, not a link error.** Nothing in
the build output flags it.

## Trap 3 — build ports ONCE, with cl.exe, for both Windows trees

The `clangcl` preset compiles **our** code with clang-cl and links with lld-link, but its
`VCPKG_TARGET_TRIPLET` is the plain `x64-windows-static-md` — the same ports the `msvc`
tree uses. That is deliberate and evidence-backed; do not "fix" it by adding a clang-cl
triplet back.

The #774 spike built a clang-cl-chainloaded triplet
(`x64-windows-static-md-clangcl`) and proved the mechanism works. In the full migration it
turned out to cost more than it was worth:

- **It broke MaterialX.** With ports built by clang-cl,
  `MeshInterchangeTest.MaterialXReadsStandardSurfaceFactors` fails — `.mtlx` parsing
  silently returns constructor defaults instead of the authored values. Same engine code,
  same lld-link, ports rebuilt with cl.exe: the test passes, and the full suite comes back
  **5688 / 6 / 2, byte-for-byte identical to the msvc tree**. The fault is in third-party
  code compiled by clang-cl, not in our code or the linker.
- **It broke libsodium**, whose non-MSVC autotools path fails under a chainloaded clang-cl
  at `configure: error: C compiler cannot create executables` (vcpkg-make hands libtool's
  `compile` wrapper a mangled command line). That needed a per-port triplet exception.
- **It doubled the cost**: a second full set of ~45 packages, a second ~8 min cold install,
  a second 2.75 GB install tree, and zero shared binary-cache entries between the trees.
- **It bought nothing measurable.** The clangcl preset exists to catch Clang warnings in
  *our* code. Third-party code was always `-Wno-error`'d out of that, and post-#773 it is
  not compiled by us at all.

Mixing is safe by construction: clang-cl targets the MSVC ABI on purpose, which is the
entire reason it exists. The whole-suite run above is the empirical confirmation.

### The gotcha to remember if a chainloaded triplet ever comes back

`VCPKG_ENV_PASSTHROUGH` folds the passed-through variable's **value** into each port's ABI
hash. A chainloaded toolchain that names its compiler by bare name (as
`cmake/ClangCLToolchain.cmake` does) needs `PATH` passed through to resolve it at all —
but `PATH` differs byte-for-byte across worktrees, shells and CI runners even when it
resolves to the same `clang-cl.exe`. With the plain form, every such difference is a cache
**miss**: builds still succeed, they are just orders of magnitude slower than a restore,
and nothing in the log says so. Use `VCPKG_ENV_PASSTHROUGH_UNTRACKED` — it makes the
variable visible without hashing its value.

## Trap 4 — a project-local configuration silently links Debug third-party libs

This project has three configurations — `Debug`, `Release`, **`Dist`** — but
every vcpkg package installs exactly two (Debug + Release). For an IMPORTED
target with no matching configuration, CMake falls back to the first entry of
`IMPORTED_CONFIGURATIONS`, in practice **Debug**. A `Dist` build would then link
debug third-party libraries against release engine code: an
`_ITERATOR_DEBUG_LEVEL` / CRT mismatch, i.e. a runtime heap fault, with a green
build log.

`cmake/SetupConfigurations.cmake` sets `CMAKE_MAP_IMPORTED_CONFIG_DIST
"Release;"` before the first consuming target is created. **Any new project-local
configuration needs the same line.**

## A dependency's option names are part of its contract — verify them, don't assume

Moving Jolt to a port surfaced two things that had been wrong or invisible for a long
time. Both are the same mistake in different directions: **a CMake `set()` for an option
name the dependency never reads is silently a no-op.**

**1. Cross-platform determinism was never actually on.** The in-tree build did

```cmake
set(JPH_CROSS_PLATFORM_DETERMINISTIC ON CACHE BOOL "" FORCE)   # <- wrong name
```

but Jolt's `Build/CMakeLists.txt` declares `option(CROSS_PLATFORM_DETERMINISTIC ... OFF)`
— **no `JPH_` prefix**. `JPH_CROSS_PLATFORM_DETERMINISTIC` is the *compile definition* Jolt
emits when that option is on, not the option itself. So the cache variable was set, nothing
read it, the option stayed OFF, and a comment two lines above asserted determinism was
enabled. The overlay port passes `-DCROSS_PLATFORM_DETERMINISTIC=ON`, which means this
migration turned determinism on **for the first time** — a real change in physics
behaviour, and the thing issue #281 wanted. (`JPH_BUILD_SHARED_LIBRARY` and
`JPH_STATIC_LIBRARY` in the same block are also not Jolt option names; they were harmless
only because Jolt defaults to static.)

Contrast `CPP_RTTI_ENABLED`, set right next to them — that one *is* a real Jolt option, so
RTTI genuinely was on. Same file, same block, one name right and one wrong, no signal
either way.

**2. Two features silently switched off.** Jolt defaults
`DEBUG_RENDERER_IN_DEBUG_AND_RELEASE` and `PROFILER_IN_DEBUG_AND_RELEASE` to **ON**, and the
in-tree build never overrode them — so the engine had `JPH_DEBUG_RENDERER` and
`JPH_PROFILE_ENABLED`. In vcpkg those are opt-in *features*, so a manifest requesting only
`rtti` turns both off. The engine adapts silently: `Physics3DSystem` and
`JoltLayerInterface` guard on `#if defined(JPH_PROFILE_ENABLED)`, and `JoltCaptureManager`'s
capture path needs `JPH_DEBUG_RENDERER`. Nothing fails to build; the code just stops
existing. The manifest now requests `debugrenderer` and `profiler` to restore parity.

**Generalisable:** when moving a dependency to a port, diff what its *defaults* gave you
against what the manifest's feature list asks for. Inherited-by-default behaviour is
invisible in the old build files precisely because nobody had to write it down. And check
each `set()` against the dependency's own `option()` declarations — a typo'd or prefixed
name never warns.

(`Jolt::Jolt` does export `JPH_CROSS_PLATFORM_DETERMINISTIC` in its
`INTERFACE_COMPILE_DEFINITIONS`, so engine TUs compiling Jolt inline code agree with the
library. Jolt's determinism build also wants precise floating point; MSVC's default is
already `/fp:precise` and this project sets no `/fp:` flag, so they match.)

## Trap 5 — "the overlay was found" is not "the option took effect"

vcpkg logs `info: installing overlay port from here` as soon as it *locates* the
port directory. That says nothing about whether the option you added actually
reached the dependency's build. Verify against the port's own CMake cache:

```powershell
Select-String CROSS_PLATFORM_DETERMINISTIC `
  $env:VCPKG_ROOT\buildtrees\joltphysics\config-*-CMakeCache.txt.log
```

This matters most for Jolt: a `CROSS_PLATFORM_DETERMINISTIC` mismatch throws no
build or link error, just divergent physics — the #281 failure class.

## Trap 6 — installing a port shadows a `find_package` you did not intend to move

`find_package(Vulkan)` in `OloEngine/CMakeLists.txt` exists for two reasons: the
`Vulkan::glslang` / `Vulkan::SPIRV-Tools` imported targets, and `Vulkan_INCLUDE_DIRS`
as the path to the **shader toolchain's** headers (`spirv_cross/`, `shaderc/`,
`glslang/`), which ship inside the installed Vulkan SDK.

The moment `vulkan-headers` became a vcpkg dependency, the vcpkg toolchain started
redirecting `find_package(Vulkan)` at the port, and `Vulkan_INCLUDE_DIR` flipped from
`C:/VulkanSDK/<ver>/Include` to `<buildDir>/vcpkg_installed/<triplet>/include`. For
`<vulkan/*.h>` that is desirable — it is what makes the pinned 1.4.357 headers win
without any ordering games. But `spirv_cross/` is not in the vcpkg tree, so the build
died with 71 × `Cannot open include file: 'spirv_cross/spirv_cross.hpp'`.

**The general shape:** vcpkg's `find_package` shim redirects by package *name*, and a
package name can cover more than the thing you asked for. When you add a port, check
what else was reading the variables that `find_package` sets — not just the target you
wanted. The fix here is `OLO_VULKAN_SDK_INCLUDE_DIR`, resolved straight from
`$ENV{VULKAN_SDK}`, with the pinned headers staged into a private directory so they
win the `<vulkan/vulkan_core.h>` lookup — see trap 8, which is why merely *ordering*
the two include dirs does not work.

This one fails loudly, at least. Its silent cousin would be a port that shadows a
`find_package` whose result still *works* but differs in version.

## Trap 7 — editing a triplet invalidates every package built with it

The triplet file's *contents* feed each port's ABI hash — that is what makes the cache
key stable across worktrees (trap 3). The flip side: a one-line edit to
`cmake/triplets/<name>.cmake` changes the hash of **every** package for that triplet
(43 on the MSVC one), so the next install rebuilds the lot. Budget for that when tuning a triplet,
and batch triplet edits rather than iterating one flag at a time.

## Trap 8 — you cannot out-order the shared vcpkg include root

If you need one specific header to win a lookup against an installed SDK, **do not try
to do it by putting `<vcpkg_installed>/<triplet>/include` earlier in the list.** It
cannot work, for a reason that is invisible in the CMake source:

- That directory is the **shared include root** every vcpkg imported target
  contributes, and imported targets contribute it marked **SYSTEM**.
- CMake dedupes your entry against theirs and keeps *one*, retaining the SYSTEM
  classification.
- MSVC emits SYSTEM includes as `-external:I` and searches **every `/I` before any
  `-external:I`**. So a plain `/I` pointing at the SDK wins regardless of where your
  entry sits.

The symptom is that a `message(STATUS ...)` proves your variable holds the right path,
the `target_include_directories()` call is plainly there — and the path is **absent
from the compile line's `/I` list entirely**, appearing only among the `-external:I`
entries. Confirm with the generated project rather than the CMake source:

```powershell
# MSVC generator: the include list actually handed to cl.exe
(Select-String -Path build\OloEngine\src\OloEngine.vcxproj `
  -Pattern 'AdditionalIncludeDirectories>([^<]*)').Matches[0].Groups[1].Value -split ';'
```

**The fix is a path nothing else contributes**: stage the headers you need to win into
a private directory (`file(COPY ...)` into `${CMAKE_BINARY_DIR}`) and put *that* on the
include path. It stays a normal `/I` in the position you chose. `OLO_WITH_VULKAN` in
`OloEngine/vendor/CMakeLists.txt` does this for `vulkan/` + `vk_video/`.

Stage into the **build** tree, not the source tree — a staged directory under
`OloEngine/vendor/` would be shared by `build/` and `build-clang/` and become a fresh
instance of the cross-tree contamination that
[build-trees-and-windows-asan.md](build-trees-and-windows-asan.md) §1 exists to prevent.

**Why this survived local verification twice:** the dev box's Vulkan SDK is 1.4.357 —
the exact version pinned — so the SDK winning produced byte-identical headers and no
observable defect. CI installs 1.4.321 and failed with `error C2065:
'VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME': undeclared identifier`. This is the same
shape as four other bugs on this PR (see the CI section): **whenever the dev box
happens to match the value CI varies, local green proves nothing.** When a fix targets
a version/path/platform difference, verify the *mechanism* (here: read the compile
line), not the outcome.

## Trap 9 — a port's usage requirements can switch on behaviour the old wiring never had

Moving a dependency to vcpkg does not only change *where the headers come from*. A port
installs a CMake package config, and that config carries the upstream project's
`target_compile_definitions` — including options whose **upstream CMake default is ON**.
If the pre-move wiring was a `DOWNLOAD_ONLY` header drop behind a bare `INTERFACE`
target, it set **no definitions at all**, so the move silently enables every
default-ON option at once. Nobody reviews a flag that appears in a generated
`<port>Targets.cmake`.

This is what issue #787 was. `cpp-httplib` moved to the port in #773; the port
propagates `CPPHTTPLIB_USE_NON_BLOCKING_GETADDRINFO`, which the old CPM block never
defined:

```cmake
# build/vcpkg_installed/x64-linux/share/httplib/httplibTargets.cmake
INTERFACE_COMPILE_DEFINITIONS "...;$<$<BOOL:ON>:CPPHTTPLIB_USE_NON_BLOCKING_GETADDRINFO>"
```

On glibc that macro routes every name resolution through `getaddrinfo_a()`, which runs
the lookup on a thread **glibc creates inside libc** (`resolv/gai_misc.c`,
`handle_requests`). That call never goes through the PLT, so **ThreadSanitizer's
`pthread_create` interceptor never sees the thread**: it has no `__tsan::ThreadState`,
and its first intercepted `malloc()` faults inside TSan's own allocator
(`__tsan::user_alloc_internal`). The process dies with a **bare SIGSEGV and no
ThreadSanitizer report at all** — TSan cannot report from a thread it does not know
about. ASan is unaffected, so the ASan job stays green, which is exactly what made this
look like a library teardown bug for two weeks.

**The tell in a backtrace:** every TSan-known thread has a `__tsan_thread_start_func`
frame between `start_thread` and the thread body. The faulting thread did not:

```
#3  __interceptor_malloc ()
#4  generate_addrinfo () at ./nss/getaddrinfo.c:1081
#7  handle_requests () at ./resolv/gai_misc.c:329
#8  start_thread ()          <-- no __tsan_thread_start_func: TSan does not know this thread
```

Two general rules fall out of it:

- **After moving a dependency to a port, diff the definitions.** `grep
  INTERFACE_COMPILE_DEFINITIONS <vcpkg_installed>/<triplet>/share/<pkg>/*.cmake` and
  compare against what the old wiring set. Anything newly ON is an un-reviewed
  behaviour change, not a build detail. This is the same "verify, don't assume" rule as
  the option-names section above, applied to the *consuming* side.
- **Filter, don't overwrite,** when you need to drop one. Rewriting the whole property
  would silently discard the port's other definitions on the next port update:

  ```cmake
  get_target_property(OLO_HTTPLIB_DEFS httplib::httplib INTERFACE_COMPILE_DEFINITIONS)
  list(FILTER OLO_HTTPLIB_DEFS EXCLUDE REGEX "CPPHTTPLIB_USE_NON_BLOCKING_GETADDRINFO")
  set_target_properties(httplib::httplib PROPERTIES
                        INTERFACE_COMPILE_DEFINITIONS "${OLO_HTTPLIB_DEFS}")
  ```

A bump is not always the answer, either: `getaddrinfo_a()` is still on cpp-httplib's
master (0.53.1) with no opt-out macro, so upgrading the port would not have fixed this.
Checking that before spending a round is cheap — `curl` the upstream header and grep it.

### Reproducing a Linux-only sanitizer crash without CI

TSan runs only in CI here, which frames a bug like this as "one hour per iteration".
It does not have to be. Ubuntu 24.04 under WSL2 matches the runner image, and the whole
`tsan-linux` job reproduces locally in one pass:

```bash
sudo apt-get install -y clang-23 lld-23 ninja-build autoconf-archive gdb   # + the job's dep list
git clone https://github.com/microsoft/vcpkg ~/vcpkg        # NOT --depth 1: the manifest
~/vcpkg/bootstrap-vcpkg.sh -disableMetrics                  # baseline commit must be present
cmake -S . -B build -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$HOME/vcpkg/scripts/buildsystems/vcpkg.cmake \
  -DVCPKG_TARGET_TRIPLET=x64-linux "-DVCPKG_OVERLAY_TRIPLETS=$PWD/cmake/triplets" \
  -DCMAKE_CXX_COMPILER=clang++-23 -DCMAKE_C_COMPILER=clang-23 \
  -DCMAKE_BUILD_TYPE=Debug -DOLO_ENABLE_TSAN=ON -DBUILD_TESTS=ON \
  -DOLO_VIDEO_FFMPEG=OFF -DOLO_WITH_USD=OFF -DOLO_WITH_ALEMBIC=OFF -DOLO_WITH_MATERIALX=OFF \
  "-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld -lstdc++exp"
cmake --build build --target OloEngine-Tests --parallel 6
```

Two things that are not obvious:

- **`-lstdc++exp` is required locally but not on the runner.** WSL had gcc-14 installed
  alongside gcc-13, clang picks gcc-14's libstdc++ headers, and `<stacktrace>` there
  needs the separate library. Without it the *final link* fails after a ~40-minute
  build.
- **Run it through `build-lock.ps1` like any other build.** A WSL build spends host RAM;
  the cross-worktree mutex does not care which kernel is compiling.

Then, to turn a bare SIGSEGV into a stack, take TSan's signal handler out of the way so
the debugger gets the fault:

```bash
cd OloEditor   # gtest_discover_tests' WORKING_DIRECTORY
TSAN_OPTIONS='halt_on_error=0:abort_on_error=0:handle_segv=0' \
  gdb -batch -nx -ex 'handle SIGSEGV stop print nopass' -ex run \
      -ex bt -ex 'thread apply all bt' \
      --args ../build/OloEngine/tests/OloEngine-Tests --gtest_filter=Suite.Case
```

`handle_segv=0` is the load-bearing part: without it TSan swallows the signal and prints
nothing, which is the state the CI log was stuck in.

## Trap 10 — the Linux triplet turns off FP contraction in every port

`cmake/triplets/x64-linux.cmake` is vcpkg's stock `x64-linux` plus
`VCPKG_C_FLAGS`/`VCPKG_CXX_FLAGS` of `-ffp-contract=off`. The root `CMakeLists.txt` has set
the same flag on the engine's own code since #1473; until #1674 it never reached the ports.

Under the GNU dialects GCC defaults to `-ffp-contract=fast` and fuses `a*b+c` into an FMA
wherever the target has one. Rocky Linux 10's GCC targets x86-64-v3 by default, so on the AMD
box, and only there, meshoptimizer's overdraw optimizer computed its cluster sort keys with
FMAs. For one of the Samoyed's ten submeshes (DogNose) a key crossed a quantization boundary,
so `meshopt_optimizeOverdraw` emitted a different triangle order. The body's topology hash
moved with it, and the shipped `Samoyed.ologroombinding` refused the Linux import with
`TargetTopologyMismatch`: 14 red showcase cases a week. A standalone harness reproduced it
exactly. GCC 13 with `-march=x86-64-v3 -ffp-contract=fast`, given Assimp's DogNose output,
printed the AMD box's hash (`beb99ff73518c3e2`); with `-ffp-contract=off` it printed the
Windows hash (`1c2a4c8132149d66`). The other nine submeshes did not change.

The overlay keeps the stock name, so build trees, `vcpkg_installed/x64-linux` and the
workflows' `triplet: x64-linux` are unchanged. Because of that, a configure without
`VCPKG_OVERLAY_TRIPLETS` would build the stock triplet without any warning. The root
`CMakeLists.txt` therefore refuses, before `project()`, any configure whose triplet has a
file in `cmake/triplets` unless that directory is the first overlay that holds the triplet
(vcpkg takes the first match by name). The Linux presets and `.github/actions/setup-vcpkg`
pass it. With no triplet named, the guard works out vcpkg's default itself; before
`project()`, `CMAKE_HOST_SYSTEM_PROCESSOR` is still empty, so it asks
`cmake_host_system_information(... QUERY OS_PLATFORM)` for the architecture.

`OloEngine/tests/Groom/ShippedGroomBindingTest.cpp` checks every shipped binding against its
body on the CPU. On the AMD box's nightly it is the test that goes red if a port's float math
diverges again. On GitHub-hosted Linux, GCC targets plain x86-64 and has no FMA to fuse, so
the test cannot see this class there.

## Per-port exceptions live in the triplet, not in a forked portfile

A triplet is loaded once *per port*, with `PORT` set, so it can carry a targeted exception
without forking upstream's portfile:

```cmake
if(PORT STREQUAL "somelib")
    set(VCPKG_BUILD_TYPE release)   # or unset a chainload, change linkage, …
endif()
```

Prefer this to an overlay port when the fix is "build this one port differently" rather
than "this port's options are wrong" — an overlay means copying the portfile, its patches
and its config templates, and re-diffing all of them on every baseline bump.

The one user today is Assimp: both triplets include
[`cmake/triplets/shared/assimp-importers.cmake`](../../cmake/triplets/shared/assimp-importers.cmake)
under `if(PORT STREQUAL "assimp")`, which turns `ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT` off and
builds only the FBX, glTF, OBJ, COLLADA and PLY importers, and only the glTF exporter that
`AssimpMeshExporter` uses. The extension a file carries does not
choose its importer. When several importers claim an extension and none accepts the file, or
none claims it, Assimp probes every compiled-in importer by signature. #1917's first batch fuzz
run reached the Quick3D importer through that probe (an attempted 3 TB allocation), and a PR run
hung the CSM importer. So a format the engine does not open is not compiled in. To support a new
Assimp format, add its importer there and its extension to `kAssimpExtensions` in
`MeshImporterRegistry.cpp`. The included file is in `VCPKG_HASH_ADDITIONAL_FILES` and in the CI
cache keys, so an edit to it rebuilds every port on both triplets once, like a triplet edit.

## The overlay ports we own

All live in `cmake/overlay-ports/`. Keep each a minimal diff against
`$VCPKG_ROOT/ports/<name>/`, and re-diff after every baseline bump.

| Port | Delta | Why |
|---|---|---|
| `joltphysics` | `CROSS_PLATFORM_DETERMINISTIC=ON` (one line) | The registry portfile hardcodes it `OFF` as a plain option, not a feature, so it cannot be selected from a manifest. `rtti` *is* a feature and needs no override. |
| `gamenetworkingsockets` | `USE_CRYPTO=libsodium`, `ice` off by default, explicit `sodium_*` cache seeding | The registry portfile hardcodes `USE_CRYPTO=OpenSSL` and takes an `openssl` dependency. Taking a whole TLS stack into the supply chain to avoid owning a portfile is a bad trade. GNS's bundled `Findsodium.cmake` searches a hand-rolled vendor-SDK layout that a vcpkg install does not have, *and* declares both the debug and release library paths as `REQUIRED_VARS` — so it is fed explicit cache variables instead of being allowed to search. |
| `snappy` | `avx-needs-immintrin.patch` | The upstream source compiles an AVX block whenever the compiler predefines `__AVX__` but includes `<immintrin.h>` only for BMI2 or SSE4.2, which the registry port turns off. Rocky Linux 10's GCC targets x86-64-v3 and predefines `__AVX__`, so the port failed to build on the AMD runner (`b523fddfd`). |
| `tracy` | `-DTRACY_ONLY_LOCALHOST` appended to the port's `VCPKG_C_FLAGS` / `VCPKG_CXX_FLAGS` | The client's static `Profiler` starts in every binary that links `TracyClient`, in every config, and by default listens on every interface (TCP 8086/8087 and a UDP broadcast). That raised the Windows Firewall prompt the first time each new binary path ran, a test binary in a fresh worktree included (#2007). A compiler define rather than the upstream `-DTRACY_ONLY_LOCALHOST=ON`, which is a `PUBLIC` definition on `TracyClient` and would recompile every engine source; only Tracy's own `TracySocket.cpp` and `TracyProfiler.cpp` read it. Profile another machine through an SSH tunnel (`ssh -L 8086:localhost:8086 <host>`). |
| `assimp` | `fbx-parser-leaks-6851.patch` (upstream assimp/assimp@589717add) + `fbx-binary-tokenizer-offset-overflow.patch` | Patches, not options, so the triplet cannot carry them. (1) FBX `Scope` and `Element` live in a `StackAllocator` and are destroyed by explicit destructor calls, so a parse error mid-tree leaked every child already parsed; FuzzAssimpMesh found it in #1917's batch run (upstream after v6.0.6). (2) `ReadScope` (`FBXBinaryTokenizer.cpp:339`) checked `(begin_cursor + prop_length) > end` on an untrusted 64-bit `prop_length`, overflowing the pointer before the comparison (and `ReadData` added untrusted offsets to `cursor` before checking `cursor > end`); FuzzAssimpMesh (UBSan) found it in PR #2075's CI run 50177817840 (not yet fixed on upstream master). Drop each patch once the baseline ships its fix, and the overlay once both have. The importer list stays in the triplet (`shared/assimp-importers.cmake`). |

## Sanitizer coverage for vcpkg ports

Keep the shared `x64-linux` triplet for Linux ASan, UBSan, and TSan CI. Engine targets are
instrumented, while compiled vcpkg ports reuse the same binary packages across those jobs. This is
option 1 from [#782](https://github.com/drsnuggles8/OloEngineBase/issues/782#issuecomment-7174676789).

ASan still intercepts allocation and free across the library boundary. Internal port operations lack
compiler-inserted ASan and UBSan checks. TSan still sees intercepted synchronization primitives,
while atomic and lock-free synchronization inside an uninstrumented port can be invisible. Known
Jolt reports and the scope of their suppressions are documented in
[`tsan.txt`](../../.github/sanitizer-suppressions/tsan.txt).

For a concrete race crossing the physics or networking boundary, evaluate a TSan configuration
that instruments Jolt and GameNetworkingSockets before adopting separate triplets for all
sanitizers. Separate triplets would split the Linux port cache across all three jobs.

The ClusterFuzzLite build is the exception. It uses `x64-linux-cflite`, which includes
`x64-linux` and also builds Assimp with `-fsanitize=fuzzer-no-link` and the job's sanitizer
(read from `OLO_CFLITE_SANITIZER`, which `VCPKG_ENV_PASSTHROUGH` hashes into the ABI, so the
ASan and UBSan builds get separate cache entries). `FuzzAssimpMesh` fuzzes Assimp itself: without
coverage the fuzzer saw 13 edges and mutated blind, and the UBSan bad-build check rejected the
target as partially instrumented.

## What did NOT move, and why

The #773 audit called 25 dependencies "clean moves". Six of them were not, and
the reasons are worth knowing before someone retries one:

| Dependency | Registry has | We use | Verdict |
|---|---|---|---|
| **sol2** | 3.5.0 + a Lua-5.5 patch | newer `develop` pin | Header-only ⇒ no compile to cache, so ~zero benefit; and the `SOL_ALL_INTEGER_VALUES_FIT` u64 contract (issue #643) is load-bearing and hard-won. |
| **lua** | 5.5.1 | 5.4.7 | A major-ish jump against a sol2 pin tested on 5.4. Pinning 5.4.7 needs a version override, which needs non-shallow registry history. |
| **stb** | 2026-08-02 (`2c980bb`, baseline `af839a4`) | `6b5799b` | The registry snapshot predates our pin by 351 commits, with changes to `stb_image.h`, `stb_image_write.h`, and `stb_truetype.h` since that snapshot. vcpkg installs its own copy as an assimp dependency under flat paths. We include our newer copy via `<stb_image/stb_image.h>` and the corresponding prefixed paths for the other headers. |
| **imguizmo** | 1.10 | ~equivalent | The port takes a hard dependency on the **imgui port**. imgui stays in-tree (hand-picked backends + `IMGUI_IMPL_OPENGL_LOADER_GLAD=1`), so moving imguizmo would link two Dear ImGui copies into one binary. |

### What moved on a second pass, and the version cost of each

The first pass kept entt, glm and tracy in-tree because the registry is behind our
pins. Revisited with an explicit decision that **recent-but-older is acceptable** in
exchange for coverage, all three moved:

| Dep | Was | Now | What that costs |
|---|---|---|---|
| **entt** | v4.0.0 (released 2026-07-22) | **3.16.0** (2025-11-19) | A major version. Safe here only because the API surface this engine touches is tiny and v3-compatible — `entt::entity`, `type_hash`, `get`, `null`, `registry`, `id_type`, `exclude`. Verified by compiling, not by reading. Also needed the include spelling `<entt.hpp>` → `<entt/entt.hpp>`, since the port installs namespaced. |
| **glm** | master @2026-04-07 | **1.0.3** (2025-12-31) | Nothing measurable: 1.0.3 is upstream's newest *release*; we were tracking unreleased master. A full suite run on each gave identical results. |
| **tracy** | v0.14.0 (released 2026-08-09) | **0.13.1** (2025-12-11) | Two real things, below. |

**Both regressions were undone by the `af839a4` baseline bump (#1673)**, which brought
entt **4.0.0** and tracy **0.14.1**. entt 4.0 needed no source change: the engine was
written against v4, `ENTT_USE_ATOMIC` is still honoured, and `type_hash` values are
unchanged (same `hashed_string` and `type_name` stripping), so stored component hashes
still match. The tracy table row and the backstop paragraph below describe the
0.13.1 interval.

**Tracy is the one with a behavioural consequence.** The port exports
`INTERFACE_COMPILE_DEFINITIONS "TRACY_ENABLE;TRACY_ON_DEMAND"`, so linking
`Tracy::TracyClient` defines both in **every** configuration. Previously the engine
defined them in Release only, and the in-tree `TracyClient` was given a matching
per-config `target_compile_definitions`. Consequences:

- Debug builds go from `E1/OD0` (profiler collecting from process start) to `E1/OD1`
  (on-demand). Less intrusive, but different.
- The client and consumer now agree *by construction*, because both sides read the
  same imported target — which matters, because **0.13.1 does not carry v0.14.0's
  config-mangled `GetProfiler` symbol**. On 0.14.0 a TRACY_ON_DEMAND mismatch was a
  loud `LNK2001`; on 0.13.1 it would be silent. The 0.14.1 port restores that
  backstop (`MANGLED_NAME_BASED_ON_CONFIG(GetProfiler)` in `TracyProfiler.hpp`), but
  still do not hand-add per-config Tracy defines on top of the imported target.
  A 0.14 client also needs a 0.14 profiler GUI to connect.
- 0.14 adds **sections**: named program phases that overlap, span frames and filter by
  category. The engine wraps them as `OLO_PROFILE_SECTION` (scoped) and
  `OLO_PROFILE_SECTION_ENTER`/`_LEAVE` (`Debug/Instrumentor.h`) with categories `Scene` (a scene
  load or editor open), `Session` (Play/Simulate, start to stop) and `Streaming` (a region
  loading or unloading). Ids are 0 while no profiler is connected, and leaving 0 is a no-op.

`TRACY_ENABLE` remains the CMake option gating whether Tracy is linked at all (the
TSan preset turns it off, per `cmake/Sanitizers.cmake`).

**Generalisable rule:** a dependency's *build cost* is what a binary cache buys
you. For a header-only library the win is one avoided clone, which is real but
small — so a header-only library is never worth a version regression. Check the
registry's version against the current pin *before* assuming a port is a clean
move; "a port exists" is not the same as "the port has our version".

### Attributing a golden-image failure to a dependency swap

Two visual-evidence tests failed after the migration, and the instinct — "429 glm
headers changed, glm is on the math path, glm did it" — was wrong. Worth recording,
because the reasoning generalises:

- `EASUVisualEvidenceTest.GTAOSurvivesRuntimeUpscaleSwitch` failed **in the full
  suite and passed in isolation** → order-dependent GPU/renderer state, not a
  dependency change. A failure that does not reproduce standalone is not evidence
  about your diff.
- `AtmosphereVisualEvidenceTest`'s two NIGHT captures failed **deterministically**
  (RMSE 13.08 / 9.40 vs a threshold of 8). Deterministic looks damning. But
  reverting glm to the in-tree pin and rebuilding reproduced **bit-identical** RMSE
  values — `13.077706847047567` both times. Identical to the last digit means the
  CPU-side math is byte-for-byte the same, which exonerates every header-only
  dependency at once.

**The cheap decisive test is a full-precision comparison, not a pass/fail one.** If
a metric comes back identical to 17 significant figures across a dependency swap,
that dependency is not in the causal path — no further bisection needed. If it
comes back merely *close*, it is.

(The atmosphere drift is therefore not attributable to this migration; the test's own
comments already flag its night goldens as the fragile ones. Confirming it is
pre-existing needs a master build, which was not done here.)

FFmpeg and OpenUSD also stay put — FFmpeg because it already has its own install
cache and the port is one of the registry's longest builds, OpenUSD because its
port opens with `vcpkg_check_linkage(ONLY_DYNAMIC_LIBRARY)` and we need the
static-monolithic `usd_m` + `/WHOLEARCHIVE`.

## The assimp/MaterialX pugixml merge is a live hazard — check it when you touch either

`MaterialXFormat` statically compiles its own **pugixml 1.9**; assimp pulls in **pugixml
1.16** (a bundled copy before #773, the vcpkg `pugixml` port after it — the port unbundles
it and takes a real dependency). Both export the same ~794 global `pugi::` symbols:

```
llvm-nm --defined-only pugixml.lib         -> 794 pugi:: symbols
llvm-nm --defined-only MaterialXFormat.lib -> the same 794, incl.
                                              ?_create@xml_document@pugi@@AEAAXXZ
```

MaterialX's own CMake tries to contain this with `CXX_VISIBILITY_PRESET hidden`, which is
an ELF concept and a **no-op on the MSVC ABI**. So `OloEngine` links both under
`/FORCE:MULTIPLE`, which keeps the first definition, and
`MeshInterchangeTest.MaterialXReadsStandardSurfaceFactors` is the only thing standing
between that merge and silently wrong materials.

Two things were established while chasing a MaterialX failure here, both worth keeping:

- **Link order is not the lever.** Putting MaterialX ahead of assimp changes which copy
  wins and does not change the outcome either way.
- **The compiler is.** The failure tracked exactly one variable — whether the ports were
  built by clang-cl or cl.exe — which is why the fix was Trap 3's shared MSVC triplet, not
  anything to do with pugixml.

**Generalisable:** a `/FORCE:MULTIPLE` duplicate-symbol merge is a standing bet on which
two specific copies collide. Moving either participant to a registry port re-rolls it, and
the port may unbundle something the merge depended on. Before moving a dependency that
participates in a forced symbol merge, check what its port unbundles — and keep the test
that proves the merge is safe.

## Cost characteristics — measure, don't assume

vcpkg installs ports **strictly sequentially** (each port's own compile is
parallelized across cores, but independent ports do not overlap). A FetchContent
build instead compiles one unified graph where every dependency's translation
units interleave across all cores at once.

The #774 spike measured this on a 3-dependency sample and found vcpkg's **cold**
install *slower* than the equivalent FetchContent cold build (127 s vs 58 s) —
the opposite of the naive expectation. The full-scale numbers for this repo are
in the table below. **The win vcpkg provides is in the cache-hit path, not the
cold-build path.** Do not assume otherwise at any scale; measure.

### Measured on this repo (issue #773, 2026-08-11)

16-core / 64 GB Windows dev box, MSVC `x64-windows-static-md`, `OLO_WITH_USD/ALEMBIC/
MATERIALX/VULKAN=ON`, `OLO_VIDEO_FFMPEG=ON`. Dependency provisioning only — the
engine's own compile is unchanged by this migration and is excluded.

| Scenario | Time |
|---|---|
| **FetchContent, first worktree** — configure (git-clone ~35 repos + CMake configure) | **6 min 26 s** |
| FetchContent, *every subsequent* worktree — identical, no sharing | 6 min 26 s |
| **vcpkg, first worktree** — cold install, 43 packages, empty binary cache | **19 min 52 s** |
| **vcpkg, every subsequent worktree** — restore 43 packages from the binary cache | **27 s** (36 s wall) |
| vcpkg configure, cache warm (manifest restore + full CMake configure) | 57 s |

The cold-install number is dominated by five ports: protobuf 7.1 min, alembic 2.7 min,
assimp 2.3 min, materialx 1.2 min, abseil 1.2 min — together 71% of the total. The
remaining 38 packages are ~6 min combined.

The cross-worktree restore was verified the strict way: a second manifest root at an
unrelated filesystem path, `--only-binarycaching` (so a miss is a hard error, not a
silent rebuild) and a read-only `files` binary source. All 43 packages restored, zero
rebuilds.

**Disk**, same configuration — this is the one axis where vcpkg is *worse*, and it is
worth knowing before assuming the migration relieves disk pressure:

| Path | Measured |
|---|---|
| `build/vcpkg_installed/` | 4.03 GB |
| `build-clang/vcpkg_installed/` (same triplet, so a pure cache restore — but its own copy on disk) | ~4 GB |
| `$VCPKG_DEFAULT_BINARY_CACHE` (machine-global, shared by every tree and worktree) | 1.10 GB |

So ~8 GB of installed trees **per worktree**, if vcpkg installed them. Trees taken from another
worktree are hard links and add a few megabytes
([below](#the-first-configure-of-a-new-windows-worktree)). `vcpkg_installed` is per-`binaryDir`, so the
two Windows trees each materialise a copy even though (since Trap 3) they now install the
*identical* package set. Pointing both at one `VCPKG_INSTALLED_DIR` would halve that; it is
not wired up because two configures writing one installed tree is a race, and the project
already forbids building the two trees concurrently for other reasons.

Against that, `OloEngine/vendor/` no longer carries sources or build output for the 21
migrated dependencies. `$VCPKG_ROOT/{downloads,buildtrees,packages}` is shared across every
worktree; prune `buildtrees` freely, it is intermediate object files regenerable from the cache.

If the binding constraint on the dev drive is space rather than time, this migration does
not help and may hurt.

## The first configure of a new Windows worktree

`cmake/FirstConfigure.cmake` runs before vcpkg does, on Windows and outside CI (#2212). A first
configure beside running builds took 20 to 65 minutes on the 28-thread dev PC, all packages being in the
binary cache already. It has three causes, and one script for each:

1. **vcpkg starts every child process with `IDLE_PRIORITY_CLASS`**
   (`system.process.cpp` in vcpkg-tool), so anything else that wants the CPU starves 7-Zip, git
   and the compiler probe. The same `vcpkg install --dry-run` took 238 s that way and 13 s at normal
   priority. In a first configure of 59 min 38 s, detecting the compiler took 35 min and unpacking
   about 2.5 min. `scripts/Set-ConfigurePriority.ps1` puts the CMake process into a job object that
   fixes the priority class, which children cannot leave. With that alone, unpacking all 119
   packages took about two and a half minutes. The script also opts the CMake process out of Windows'
   power throttling, which keeps processes without a window on the efficiency cores.
2. **Each worktree unpacked the same 4.7 GB.** `scripts/Seed-VcpkgPackages.ps1` asks vcpkg for the
   ABI hash of every package this tree needs (`--dry-run --x-write-nuget-packages-config`) and
   links the files of another worktree whose installed set is exactly that. Different, unfinished
   or half-deleted trees are refused, and the normal install runs.
3. **FetchContent runs a sub-build of about 25 processes per repository**, where starting one
   process takes 0.1 to 0.5 s on the busy PC. `scripts/Seed-VendoredSources.ps1` clones the
   repositories pinned to a commit from another worktree. Patched ones (glad, FSR2) are left to
   FetchContent.

Facts to know before changing it:

- **vcpkg's machine-wide lock is a file in the buildtrees directory.** The installed and the packages
  directory have one each. The dry run therefore uses directories of its own
  (`olo-vcpkg-check` in the shared git directory) and does not wait for a running install.
- **Hard links are safe because vcpkg removes a file before it installs another in its place**
  (`install_files_and_write_listing`), and our builds only read. In 14 worktrees, some weeks old,
  no installed file was newer than vcpkg's status file. vcpkg writes its own records in place, so
  the `vcpkg/` folder is copied. A link can be deleted while another worktree has the file open.
- **vcpkg hashes a port's bytes.** An overlay port with other line endings is another package.
- **CMake's direct population (`CMP0168`) is not the answer to cause 3.** It keeps its stamps per
  build tree, so a second build tree would delete and clone again the sources both share. Neither
  is `CPM_SOURCE_CACHE`: it changes include paths, and with them every compiler-cache key.
- **`VCPKG_MANIFEST_INSTALL` and `FETCHCONTENT_SOURCE_DIR_<NAME>` are set for one configure only.**
  Left in the cache they would hide a changed manifest or pin.

Measured on 2026-12-23 with two to three builds and two to four test runs beside it: 72, 83, 115 and
117 s. The way before took 59 min 38 s, of which 19 min were a checkout of the port recipes that a
machine normally has already. The parts of the 115 s run: vcpkg's check and the links 35 s, glad and FSR2 19 s, the rest
compiler checks, `find_package` and generating. Inside vcpkg's check the largest part is
Visual Studio's `vcvarsall.bat`, 7 to 26 s.

## Forcing a cold build vs. a cache hit when debugging

```powershell
# Force a genuine from-scratch port build (bypass the binary cache):
$env:VCPKG_BINARY_SOURCES = "clear"

# Cache-hit only — fail instead of building, to PROVE a restore path works:
$env:VCPKG_BINARY_SOURCES = "clear;files,$env:VCPKG_DEFAULT_BINARY_CACHE,read"

# Which happened? The install log distinguishes them explicitly:
#   "Restored N package(s) from …"   <- cache hit
#   "Building <port>…"               <- cold build
```

Use a build tree without `vcpkg_installed`: vcpkg does nothing for packages that are installed. A new
worktree does not link its packages from another one while `VCPKG_BINARY_SOURCES` is set, whatever
its value, and the configure log says so. Unset it afterwards.

`vcpkg install --dry-run` prints the full resolved plan (versions, features,
which overlay served each port) in seconds and is the right first check after
editing the manifest — it validates the baseline, the port names, the feature
names and both overlays without building anything.

## CI

`.github/actions/setup-vcpkg` is the single place CI wires this up. It resolves
`VCPKG_ROOT` (the GitHub-hosted runners' preinstalled clone, or a fresh clone
under `RUNNER_TEMP` for the self-hosted GPU runner), disables `core.fsmonitor`
(trap 1), fetches the manifest's baseline commit, and selects vcpkg's `files`
binary source. Hosted runners restore/save the directory with Actions cache;
self-hosted runners keep it in a persistent directory. The pinned tool removed
the `x-gha` provider; its warning does not make setup fail.

Consume the complete `vcpkg help binarycaching` output when checking provider
support under `pipefail`. `grep -q` can exit after finding `files`, close the pipe
and make vcpkg fail with SIGPIPE. The resulting pipeline failure then incorrectly
reports the supported provider as absent. Use `grep -E ... > /dev/null` so the
reader drains the output while command failures and missing providers still fail.
