# Self-hosted Linux runners

Provisioning notes for the runners behind
[`.github/workflows/gpu-conformance-amd.yml`](../../.github/workflows/gpu-conformance-amd.yml)
(the nightly, and through it the weekly
[`gpu-conformance-amd-showcase.yml`](../../.github/workflows/gpu-conformance-amd-showcase.yml),
which runs the DogShowcase, Breed and DogPlay evidence the nightly leaves out, #1630)
and the Linux CI jobs in
[`asan.yml`](../../.github/workflows/asan.yml),
[`vulkan-off.yml`](../../.github/workflows/vulkan-off.yml) and
[`steam-stub.yml`](../../.github/workflows/steam-stub.yml).

**One box, two runner pools, and the labels are the whole separation:**

| Runner(s) | Labels | Serves |
|---|---|---|
| ~~`olo-gpu-amd`~~ | ~~`self-hosted,Linux,X64,gpu-amd`~~ | **RETIRED 2026-09-20.** Held no capability `olo-ci` lacks (same Unix user, same `video`/`render` groups, same `/dev/dri/renderD128`), while costing a third dispatch slot against an account slice sized for two heavy jobs. `gpu-conformance-amd.yml` requests `olo-ci`, and the registration is removed — see [§7 Retiring a runner](#7-retiring-a-runner) for the procedure. Everything below is kept for the provisioning detail, which still describes how the GPU is reached from this host; it is how a `olo-ci` job gets a hardware context today. |
| `olo-ci-1`, `olo-ci-2` | `self-hosted,Linux,X64,olo-ci` | by default **one** Linux sanitizer job — ASan + LSan, and only on a same-repo PR that trips the `native` paths filter; UBSan and TSan defaulted to hosted in [#1219](https://github.com/drsnuggles8/OloEngineBase/issues/1219) and return here only via their rollback variable — plus `vulkan-off` and `steam-stub` on PRs that touch their seams (and `steam-stub` on every `ci-full-checks` PR) and on every master push that changes more than tooling or docs (#2213), and the nightly GPU-under-sanitizer job. Fork PRs and `force_hosted` dispatches never route here at all. |

**The Linux sanitizer jobs run here with hosted parity** (#1015): every ctest-launched test
process gets `--olo-gl-backend=none`, so the GL-gated tests skip exactly as they do on a
hosted runner. The compiler is the same as hosted too, since #1036: **clang-23**, taken from
an LLVM release tarball at `/opt/llvm-23.1.0` because Rocky 10 packages no clang above 21.
That closed a confound rather than a bug -- #1010's measurement (215 failures of 6,909 here
against 1 of 6,940 hosted) was two engine bugs the GPU exposed, not the toolchain — see
[self-hosted-linux-toolchain.md](self-hosted-linux-toolchain.md).
The GPU-under-sanitizer coverage is its own scheduled job,
[gpu-sanitizers-amd.yml](../../.github/workflows/gpu-sanitizers-amd.yml).

Host-level rules (the update timer, the GPU resets, what the runners share) are in
[self-hosted-host-hygiene.md](self-hosted-host-hygiene.md); the root steps are one script,
`scripts/setup-olo-ci-host.sh`.

Git LFS is also required for the versioned model and fur sources. The host setup
script installs it; an existing Rocky host needs `sudo dnf install git-lfs` once.
CI checks `git lfs version` and runs `git lfs pull` per checkout against the
persistent store `$HOME/.cache/oloengine-lfs`. Each job logs the bytes it fetched,
with a warning when that is non-zero, because LFS bandwidth is a monthly quota
([ci-lfs-bandwidth.md](../agent-rules/ci-lfs-bandwidth.md)). It does not install
system packages on a self-hosted runner.

Neither pool requests the other's label, so a CI job can never queue in front of
the nightly and the nightly can never starve CI. Do not "tidy" these into one
label set.

## Why this box exists

### For the GPU nightly — the original reason

The one thing GitHub cannot sell at any price: **a real GPU**.

Every test gated on `RenderPropertyFixture`'s GL-context check — 97 test
files — currently hits `GTEST_SKIP() << "no usable GL 4.6 context available"` in
CI. That is the visual, golden and perf third of the renderer pyramid running
nowhere but a developer's Windows box, in a repository whose own rules say
rendering changes must be verified against pixels.

`cross-vendor.yml` substitutes Mesa llvmpipe, but llvmpipe is a *third software
implementation*, not a second **vendor**. It cannot catch AMD GLSL-compiler or
driver divergence from the NVIDIA hardware the goldens are baselined on.

### For the Linux CI jobs — added by #1009

**This section previously said the opposite**, and the correction is the point:

> ~~It is not a cost or speed measure… Moving existing jobs here would save
> nothing — the CI critical path is Windows, and the three Linux sanitizer jobs
> already finish before those.~~

Measured over 250 runs in a 36-hour window (`gh run list --json`, medians):

| Workflow | trigger | n | median |
|---|---|---|---|
| Windows | pull_request | 27 | **159.5 min** |
| Sanitizers | pull_request | 24 | **154.4 min** |

Five minutes apart is **co-critical**, not "already finish before those". The
claim was written from an earlier, faster state of the suite and was never
re-measured.

It is still true that hosted runners are free for a public repo, so this is not a
cost measure. What the box buys is what an Actions cache structurally cannot:

- **Caches that simply persist.** No upload, no download, no 10 GB repository cap,
  and — the one that actually bit — no post-job save step for a cancellation to
  skip. See [ci-cache-that-looks-alive.md](../agent-rules/ci-cache-that-looks-alive.md).
- **Capacity off the hosted pool**, which the Windows jobs then have to themselves.

**Be honest about what it does NOT buy:** the box is Linux, so it cannot take
Windows, and Windows is the 159-minute ceiling. Moving Sanitizers here removes a
co-critical path; it does not move the wall clock on its own.

## Verified host capability

Confirmed working on the target box before any of this was written:

| | |
|---|---|
| GPU | AMD Radeon RX 5600 XT — Navi 10, PCI `1002:731F` |
| Driver | `amdgpu`, `/dev/dri/card0` + `/dev/dri/renderD128` |
| Userspace | Mesa 25.2.7 — `radeonsi_dri.so`, RADV (`radeon_icd`) |
| Context | **OpenGL 4.6 Core, GLSL 4.60** via `EGL_MESA_platform_surfaceless` |
| Display server | **none** — no X, no Wayland (`multi-user.target`) |
| CPU / RAM | Ryzen 7 3700X (8C/16T) / 31 GiB |
| Toolchain | cmake 4.4.0, ninja 1.13, clang 23.1.0 at `/opt/llvm-23.1.0` (what CI builds with, #1036) over clang 21.1.8 (system, the fallback and the host default), gcc 14.3.1, python 3.12 |

Headless offscreen render + readback was verified pixel-exact (FBO clear to
`0.25,0.5,0.75,1.0` → readback `64,128,191,255`, `glGetError() == 0`).

Note the software EGL device (`EGL_MESA_device_software`) is also enumerated on
this host and **fails** to produce a 4.6 core context — which is why the
workflow's preflight explicitly rejects `llvmpipe`/`softpipe`/`swrast` rather
than trusting that a context implies hardware.

## How the headless context works

The suite used to get its GL context only from GLFW, which on Linux needs an
X11 or Wayland display. This host has neither, so `glfwCreateWindow` failed and
every GPU test skipped — the exact condition the runner exists to eliminate.

`RenderPropertyTest.cpp` now selects a backend via **`--olo-gl-backend`**:

| Value | Behaviour |
|---|---|
| unset (*Auto*) | GLFW first, then EGL if GLFW can't reach a display server |
| `glfw` | GLFW only — the unchanged local-developer path |
| `egl` | EGL only — what this workflow pins |

CI pins `egl` deliberately. Under *Auto* a broken display server would silently
switch backends, and two backends can produce subtly different pixels — a golden
baseline has to know which one produced it.

The EGL path tries `EGL_MESA_platform_surfaceless` first, then falls back to
enumerating EGL devices and taking the first backed by a DRM render node.
Skipping node-less devices is not cosmetic: Mesa also publishes an
`EGL_MESA_device_software` device, and binding it would hand us llvmpipe while
the run is labelled with a hardware vendor's golden set.

libEGL is discovered optionally in `OloEngine/tests/CMakeLists.txt`
(`OLO_TESTS_HAVE_EGL`). Where it is absent the GLFW-only path remains and those
tests skip exactly as before, so this cannot break a build.

Two implementation notes worth preserving:

- The EGL headers are included with `EGL_NO_X11` / `MESA_EGL_NO_X11_HEADERS`.
  Without them `<EGL/eglplatform.h>` drags in `<X11/Xlib.h>`, which defines
  `None` as a bare `0L` macro and mangles every `None` enumerator in the engine
  headers (`MeshComponent::Primitive::None` among them).
- The context is surfaceless — no default framebuffer. That is fine because
  every pixel the suite inspects is read back from an FBO.

Do **not** reach for Xvfb as an alternative: it is a software rasteriser, i.e.
llvmpipe with extra steps, and would produce "AMD" goldens that are nothing of
the sort.

### Guarding against a green-but-empty run

The job's own worst failure mode is that the EGL path breaks, every GPU test
calls `GTEST_SKIP()`, and the nightly passes having verified nothing. The
**"Assert GPU tests actually ran"** step parses the gtest XML and fails the run
if *any* test skipped for want of a context. It matches both gate sites, which
word their skip differently:

- `RendererAttachedTest.cpp` — *"no usable GL 4.6 context available"*
- `OLO_ENSURE_GPU_OR_SKIP()` — *"No GPU / GL 4.5+ context available…"*

If you add a third GPU gate with new wording, add its phrase there too.

## Host provisioning

### 1. Packages

Most of the toolchain is already present. Mirroring `asan.yml`'s Linux
dependency set, on Rocky 10:

**Everything the build needs must be installed system-wide** (`/usr`, `/opt`) —
never in a person's home directory. `/home/obueker` is mode `0700`, so anything
under it is invisible to `gh-runner-olo`. This bit three separate times during
bring-up: the Vulkan SDK, the runner tarball, and finally `cmake`/`ninja`, which
were pip installs in `/home/obueker/.local/bin` and produced a bare `cmake:
command not found`. The workflow now preflights the toolchain so the error names
the cause.

```bash
sudo dnf install -y \
  cmake ninja-build ccache gcc gcc-c++ \
  vulkan-loader-devel vulkan-headers \
  mesa-libGL-devel mesa-libEGL-devel libglvnd-devel \
  libX11-devel libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel libXext-devel \
  wayland-devel wayland-protocols-devel libxkbcommon-devel \
  glslang-devel spirv-tools \
  python3-jinja2 \
  autoconf autoconf-archive automake libtool pkgconf-pkg-config \
  curl zip unzip tar
```

**The last two rows are required since the vcpkg manifest migration (#773/#781)**,
and they are separate requirements that fail at different stages:

- **autotools** — ports with an autotools Linux build (libsodium is the one in
  this manifest) need `autoconf`/`automake`/`libtoolize`/`autoconf-archive`/
  `pkg-config` from the system. Fails during the port build.
- **`curl zip unzip tar`** — vcpkg's *own* `scripts/bootstrap.sh` requires these
  before it will build `vcpkg-tool`, so a miss here fails earlier than any port,
  with vcpkg's own "Could not find zip" help text rather than our message. This
  host had neither `zip` nor `unzip` on a fresh Rocky 10 install. **Install all
  four together**: bootstrap.sh reports only the *first* missing one, so fixing
  the name it prints just surfaces the next on the following run.

The `setup-vcpkg` composite action *verifies* both sets on a self-hosted runner
and fails with a provisioning message naming this section — it only auto-installs
on GitHub-hosted images, where passwordless sudo + apt-get exist. (An earlier
version ran `sudo apt-get` unconditionally, which died on this Rocky host with
"sudo: a terminal is required to read the password" and kept the nightly red for
days before the suite ever built.)

Both gaps share one root cause worth remembering when adding any new build
dependency: **GitHub-hosted images ship a large implicit toolchain**, so a
requirement that is invisible on `ubuntu-latest` is a hard provisioning step
here. This box is the only place such a gap can surface, and it surfaces as a
red nightly nobody reads.

**`python3-jinja2` from dnf, not `pip install --user`.** glad2's code generation
imports jinja2, and `--user` installs it into the *installing* user's home —
invisible to `gh-runner-olo` for the same `0700` reason as everything else. That
mistake cost a run: all three preflights passed and the build died four minutes
in on `ModuleNotFoundError: No module named 'jinja2'`. The toolchain preflight
now checks importable modules as well as binaries.

The X11/Wayland `-devel` packages are needed to *build* GLFW even though no
display server runs — GLFW compiles its backends unconditionally.

### 1b. Vulkan SDK (required — distro packages are not enough)

`OloEngine/CMakeLists.txt` raises `FATAL_ERROR` at configure time on the first
missing shader library, and it needs **shaderc, glslang, SPIRV-Tools and
SPIRV-Cross**, not just the loader. Rocky ships `vulkan-loader` but none of
those, so configure fails with:

```
Required shader library not found: SHADERC_LIB.
```

Install the LunarG SDK **somewhere the runner user can actually reach** — on this
host that means `/opt/vulkan-sdk/<version>/`, root-owned and world-readable. It
must *not* live in a person's home directory: `/home/obueker` is mode `0700`, so
the runner user cannot traverse into it even though the SDK's own subdirectories
are world-readable. Point CMake at it with a single prefix, which resolves Vulkan
*and* all the shader libraries at once:

```
-DCMAKE_PREFIX_PATH="$VULKAN_SDK"
```

Export `VULKAN_SDK` for the runner service — add it to `actions-runner/.env`, so
every job inherits it:

```
VULKAN_SDK=/opt/vulkan-sdk/1.4.350.1/x86_64
```

> **Version note (#691):** ADR 0010's *tooling* floor is SDK
> **1.4.357.0** — the first SDK whose GPU-assisted validation understands
> `VK_EXT_descriptor_heap`. The 1.4.350.1 install above predates that: the
> engine builds and the device-gated tenants run (the capability gate reads
> *driver* extensions, not the SDK), but GPU-AV diagnostics for heap traffic
> are unavailable until the SDK is upgraded. When touching this host, prefer
> installing 1.4.357.0+ alongside and repointing `actions-runner/.env`.

The workflow preflights this and fails with a "provision the runner" message
rather than a CMake stack trace several minutes into configure.

### 1c. Caches outside the workspace

The workflow wipes the workspace and `actions/checkout` cleans it, so anything
under it is gone every run — including `OloEngine/vendor/`, where CPM and
FetchContent place vendor sources. Without caches sited elsewhere, every nightly
re-downloads and rebuilds the entire vendor set.

The GPU nightly points its two at the runner user's home:

```
CPM_SOURCE_CACHE=/home/gh-runner-olo/.cache/cpm
CCACHE_DIR=/home/gh-runner-olo/.cache/olo/ccache
CCACHE_SLOPPINESS=pch_defines,time_macros,include_file_mtime,include_file_ctime
```

`CCACHE_SLOPPINESS` is not optional: every engine target uses a precompiled
header and ccache will not cache a PCH-using compile without it. The GPU job ran
for weeks with a warm cache directory and a 100 % uncacheable build
([compiler-cache-uncacheable-compiles.md](../agent-rules/compiler-cache-uncacheable-compiles.md)).

The `.cache/olo/` set is created by `scripts/setup-olo-ci-runners.sh` and shared
with the CI jobs added by #1009:

| Path | Written by | Notes |
|---|---|---|
| `~/.cache/olo/ccache` | ccache, **shared by every job** | bounded at 30 GiB by the setup script |
| `~/.cache/olo/vcpkg-binary-cache` | vcpkg (`files` provider), shared | **not pruned by default** — see below |
| `~/.cache/olo/vcpkg-<runner-name>` | the vcpkg clone itself, **per runner** | |
| `~/.cache/olo/cpm` | CPM / FetchContent, shared | |

Two of those distinctions are load-bearing, and both come from the same fact:
**two runner instances share one Unix account.**

- **ccache, not sccache.** sccache is a per-*user* daemon, and the first client to
  start it fixes the server's environment — so a second concurrent job's
  `SCCACHE_DIR` is silently ignored, which is the exact genre of failure this
  work exists to remove. ccache is a process per compiler invocation with an
  on-disk format built for concurrent writers. One shared directory is right:
  ccache hashes the full command line, so `-fsanitize=address` and
  `-fsanitize=thread` objects cannot collide, and a single large LRU beats
  several fixed-size ones. The hosted arm keeps sccache, where a job owns the VM.
- **The vcpkg clone is per runner.** `setup-vcpkg` does not treat it as read-only
  — it `git checkout --force --detach`es to the manifest baseline and runs
  `bootstrap-vcpkg.sh` in it. Two jobs sharing one clone would race on the index
  lock, on `downloads/`, and (silently, which is worse) on the version database,
  which one job can swap out from under another's install. `RUNNER_NAME` is
  unique per instance and stable across runs, so each keeps its own warmth.

The binary *cache* is shared deliberately — the `files` provider writes to a temp
path and renames, so concurrent WRITES are safe and sharing is the whole point.

Concurrent **deletes** are not, which is why nothing prunes that directory
automatically. A restore is "does `<abi>.zip` exist?" followed by "decompress
`<abi>.zip`"; deleting between the two is not an error anywhere — vcpkg treats the
restore as unavailable and rebuilds the port. A prune on `olo-ci-1` would silently
cost `olo-ci-2` a from-source build with no failure and no log line saying why.
Serialising it properly needs a lock the vcpkg install also takes, and that install
runs in the caller's configure step, outside `setup-vcpkg`.

An unsafe bound is worse than no bound, and no bound is not urgent here (~330 MiB
against 233 GiB free), so eviction is opt-in: set `OLO_VCPKG_CACHE_PRUNE=1` when no
other job is active. The size is printed on every run regardless, so the directory
cannot grow unnoticed.

**Why local disk rather than `actions/cache`, in one line:** an entry on local
disk has no post-job save step for a cancellation to skip, no ref scoping, and no
10 GB cap — the three defects in
[ci-cache-that-looks-alive.md](../agent-rules/ci-cache-that-looks-alive.md). The
`actions/cache` restore and save steps in those workflows are therefore
`runner.environment == 'github-hosted'`-gated: on this box a restore would
overwrite the live cache with an older snapshot of itself.

`rm -rf ~/.cache/olo` is a safe full reset; the next run is simply cold.

> **`install -d` does not chown the parents it creates.** `install -d -o user
> a/b/c` applies `-o`/`-g`/`-m` to the *final* component only; every intermediate
> directory it makes along the way is left owned by the invoking user — root — at
> mode 0755. The runner user can then traverse `~/.cache/olo` and cannot create
> anything in it, so the pre-made directories work and everything a workflow makes
> later does not. The first self-hosted run died on exactly that, four minutes in,
> with three correctly-owned sibling directories in plain sight:
>
> ```
> fatal: could not create work tree dir
> '/home/gh-runner-olo/.cache/olo/vcpkg-olo-ci-2': Permission denied
> ```
>
> `setup-olo-ci-runners.sh` now creates and chowns `~/.cache` and `~/.cache/olo`
> explicitly, and `setup-vcpkg` asserts the directory is writable before handing
> the path to git — otherwise the retry loop (which is there for network flakes)
> repeats a permission error four times and it reads as a network fault.

### 1d. Why the interchange formats are switched off

Beyond cost, `OLO_WITH_USD=ON` **cannot complete as a non-root user**: OpenUSD's
`pxr/cmake_install.cmake` installs `pxrConfig.cmake` to an absolute path,
ignoring `cmake --install --prefix`, and dies with

```
file INSTALL cannot copy file ".../pxrConfig.cmake"
to "/usr/local/pxrConfig.cmake": Permission denied
```

The workflow passes `-DOLO_WITH_USD=OFF -DOLO_WITH_ALEMBIC=OFF
-DOLO_WITH_MATERIALX=OFF`, which is correct on its own merits (none of them
affect GPU rendering conformance) and sidesteps this too.

### 1e. Gotcha when building locally alongside another tree

CPM/FetchContent subbuilds live in the **shared source tree**
(`OloEngine/vendor/`), not the build directory, and are stamped with the
generator that created them. A second build tree using a *different* generator
fails at configure with:

```
Error: generator : Ninja
Does not match the generator used previously: Ninja Multi-Config
```

Use the same generator as any existing tree, or wipe `OloEngine/vendor/`. CI is
unaffected — it always starts from a wiped workspace.

### 2. Dedicated, isolated user

The host already runs `gh-runner-1/2/3` for a **private** repository. This
runner serves a **public** one, which is a materially different trust level: a
compromise here must not reach those runners or their secrets.

```bash
sudo useradd -m -s /bin/bash gh-runner-olo
sudo usermod -aG render,video gh-runner-olo    # GPU access
```

Do not add it to `wheel`. Do not share a home directory, work directory, ccache
directory, or any credential with `gh-runner-1/2/3`.

`/dev/dri/renderD128` is currently mode `0666` on this host, so the `render`
group is belt-and-braces rather than strictly required — but set it anyway, in
case the permissive mode is a distribution default that changes.

### 3. Register the runner

A tarball is staged at `/home/obueker/actions-runner-linux-x64-2.336.0.tar.gz`.

**Extract it as root, not as the runner user.** `/home/obueker` is mode `0700`,
so `gh-runner-olo` cannot traverse into it and `tar` fails with `Cannot open:
Permission denied` before reading a byte — the same reason the Vulkan SDK has to
be relocated to `/opt` above. Extract, hand ownership over, then register as the
runner user:

```bash
RUNNER_DIR=/home/gh-runner-olo/actions-runner
sudo install -o gh-runner-olo -g gh-runner-olo -m 700 -d "$RUNNER_DIR"
sudo tar xzf /home/obueker/actions-runner-linux-x64-2.336.0.tar.gz -C "$RUNNER_DIR"
sudo chown -R gh-runner-olo:gh-runner-olo "$RUNNER_DIR"

sudo -u gh-runner-olo -- "$RUNNER_DIR/config.sh" \
  --url https://github.com/drsnuggles8/OloEngineBase \
  --token <REGISTRATION_TOKEN> \
  --name olo-gpu-amd \
  --labels self-hosted,linux,x64,gpu-amd \
  --work _work \
  --unattended --replace
```

`config.sh` prints a few `ldd: ./bin/lib*.so: No such file or directory` lines
from its dependency probe (it uses relative paths from the wrong directory).
They are cosmetic — registration and `Runner.Listener` both work regardless.

Mint the token with `gh api -X POST
repos/drsnuggles8/OloEngineBase/actions/runners/registration-token --jq .token`
(or **Settings → Actions → Runners → New self-hosted runner**). It expires after
an hour.

**Not `--ephemeral`, deliberately.** An ephemeral runner deregisters after one
job and must be re-registered with a fresh token, which in practice means
storing a long-lived PAT on the box — trading one risk for another. The value of
ephemerality is low here because the workflow has no `pull_request` trigger, so
only repo-owned code ever runs, and it wipes the workspace as its first step.
Revisit this if the runner is ever pointed at a workflow that untrusted code can
reach.

### 4. Service

The host's existing runners start via **user-level systemd with lingering**
(`/var/lib/systemd/linger/`), so match that rather than installing a system unit
with `svc.sh`:

```bash
sudo loginctl enable-linger gh-runner-olo
# ~/.config/systemd/user/actions-runner-olo.service -> ExecStart=<dir>/run.sh
sudo -u gh-runner-olo XDG_RUNTIME_DIR=/run/user/$(id -u gh-runner-olo) \
    systemctl --user enable --now actions-runner-olo.service
```

### 5. One-shot setup script

All of the above — user, SDK relocation, unpack, register, `.env`, caches,
linger, unit — is scripted and idempotent. Run it as root with a freshly minted
token:

```bash
sudo bash scripts/setup-olo-runner.sh \
  "$(gh api -X POST repos/drsnuggles8/OloEngineBase/actions/runners/registration-token --jq .token)"
```

Verify afterward:

```bash
gh api repos/drsnuggles8/OloEngineBase/actions/runners \
  --jq '.runners[]|{name,status,busy,labels:[.labels[].name]}'
```

### 6. The CI runner pool (#1009)

The Linux sanitizer, vulkan-off and steam-stub jobs run here too. They need more
packages than the GPU nightly (which builds with GCC and takes its shader
toolchain from the LunarG SDK) and their own runner instances. Both are in one
idempotent script:

```bash
sudo bash scripts/setup-olo-ci-runners.sh   "$(gh api -X POST repos/drsnuggles8/OloEngineBase/actions/runners/registration-token --jq .token)"
```

It installs `clang`/`lld`/`compiler-rt`, `mesa-libEGL-devel`, `nasm` and the
X/Wayland `-devel` set; creates the `~/.cache/olo/*` directories from §1c; and
registers `olo-ci-1` and `olo-ci-2` with labels `self-hosted,linux,x64,olo-ci`
under user systemd, exactly like the GPU runner.

**Both Linux arms build with clang-23** (#1036, #1095), from the same official LLVM
release tarball at the same `/opt/llvm-23.1.0` prefix: on the box installed by
`scripts/setup-olo-ci-host.sh`, because EPEL on Rocky 10 tops out at `clang20` and
ships no `clang22` or `clang23`; on a hosted runner installed per run by
`.github/actions/setup-llvm-linux`, because apt.llvm.org — which is where the hosted
arm used to get it — publishes only a rolling *snapshot*, and sccache hashes the
compiler into every cache key. (ubuntu-24.04's default libstdc++ still supplies
`std::forward_like`; only the compiler moved.) The prefix is versioned and deliberately off the
system `PATH`, so Rocky's clang 21 stays the default for everything else on this
host — including the other repository's runners.

An earlier `clang-19` pin here named `/usr/lib64/llvm19/bin`, a directory that does
not exist on the box, and nothing checked: every self-hosted sanitizer run had
silently been taking the fallback for as long as the pin stood. So this pin is
**asserted** — `setup-linux-build` requires the path to be executable and to report
major 23 before it uses it, and it verifies the sanitizer runtimes of whatever
compiler it ended up with. Every failure mode emits a `::warning` and falls back
rather than failing: it must not take the box out, since every same-repo PR's
sanitizer jobs land here.

**Read the job's `toolchain:` line rather than assuming**, and read it before
concluding the box is broken when a self-hosted job fails and its hosted fallback
passes: it prints an absolute path under `/opt` when the pin is in effect and a
bare `clang++` when it is not. The full rule, why the prefix carries its own
ICU 70 so the tarball's LLD can start at all, and the evidence that the old
version skew was never the cause of #1010's 215 failures are in
[self-hosted-linux-toolchain.md](self-hosted-linux-toolchain.md).

**Why two CI runners and not three.** 31 GiB total. A sanitizer build is the
heaviest thing that lands here — clang++ takes ~3 GB per instrumented TU, the
jobs are pinned to `--parallel 2`, and the link is the real spike (which is why
they use lld). Budget ~9 GiB per concurrent job, reserve ~4 GiB for the OS, and
27 GiB leaves three concurrent slots — one of which `olo-gpu-amd` already holds.
The box also hosts `gh-runner-1/2/3` for a private repository, so "normally idle"
is not "always idle". `CI_RUNNER_COUNT=1` is the lever if memory pressure ever
shows up; raising it above 2 wants a measurement first.

Note the Linux sanitizer jobs use the **Unix Makefiles** generator, so the root
`CMakeLists.txt` link job pool (`OLO_LINK_JOBS`) does not apply — it is
Ninja-only. Their link concurrency is bounded only by `--parallel 2`, i.e. up to
2 jobs × 2 links on this box. That is the pessimistic worst case behind the
9 GiB figure above.

### 7. Retiring a runner

Changing a workflow's `runs-on` stops work being *scheduled* onto a runner. It does
**not** retire it: the runner stays registered, keeps a heartbeat, and still counts as a
dispatch slot that any workflow requesting its labels can reach. Both steps are required,
and the order matters — deregister first, so nothing can be dispatched to a runner whose
service you are about to stop.

Removal needs a **removal token**, which is not the registration token and expires the
same way. `gh` can mint one with repo admin:

```bash
# 1. Confirm it is idle. Never remove a runner mid-job.
gh api repos/drsnuggles8/OloEngineBase/actions/runners \
    --jq '.runners[] | select(.name=="olo-gpu-amd") | "\(.status) busy=\(.busy)"'

# 2. Deregister, as the runner user, from its own directory.
tok=$(gh api -X POST repos/drsnuggles8/OloEngineBase/actions/runners/remove-token --jq .token)
sudo -u gh-runner-olo bash -c "cd /home/gh-runner-olo/actions-runner && ./config.sh remove --token $tok"

# 3. Only now stop and disable the unit.
sudo -u gh-runner-olo XDG_RUNTIME_DIR=/run/user/$(id -u gh-runner-olo) \
    systemctl --user disable --now actions-runner-olo.service

# 4. Verify it is gone from BOTH sides.
gh api repos/drsnuggles8/OloEngineBase/actions/runners --jq '.runners[].name'
pgrep -u gh-runner-olo -af Runner.Listener
```

Leave the runner *directory* in place unless you are reclaiming disk: `.credentials` and
`.runner` are removed by `config.sh remove`, so the tree is inert, and its `_work` tree is
full of absolute paths that a future runner cannot reuse anyway.

**Do not simply stop the service and call it retired.** A registered-but-offline runner is
the state that makes a queued job wait for a machine that will never take it, and it is
what this host looked like between the workflow change and the deregistration.

## GitHub-side settings

`gpu-conformance-amd.yml` is structurally safe: it has no `pull_request` or
`pull_request_target` trigger, so a fork PR can never schedule onto this box.

**The CI jobs added by #1009 DO have a `pull_request` trigger**, so for them the
boundary is an expression in `runs-on`:

```yaml
runs-on: ${{ (github.event_name != 'pull_request'
              || github.event.pull_request.head.repo.full_name == github.repository)
             && fromJSON('["self-hosted","linux","x64","olo-ci"]') || 'ubuntu-24.04' }}
```

A fork PR takes the `ubuntu-24.04` arm, which is a throwaway VM — fork code never
reaches this machine.

`vars.OLO_LINUX_SELF_HOSTED` is the kill switch, and it is deliberately the FIRST
term so it can only ever move a job back to a hosted runner, never onto the box:

```bash
# on
gh api -X POST repos/drsnuggles8/OloEngineBase/actions/variables   -f name=OLO_LINUX_SELF_HOSTED -f value=true
# off (or just delete the variable)
gh api -X PATCH repos/drsnuggles8/OloEngineBase/actions/variables/OLO_LINUX_SELF_HOSTED   -f name=OLO_LINUX_SELF_HOSTED -f value=false
```

It exists for two reasons. A `runs-on` naming a label set nobody serves does not
fail, it **queues** — for up to 24 hours — so the workflows had to be able to
land before the runners existed. And the blast radius here is the entire CI
system: turning the box off should be one API call by whoever is awake, not a
revert commit that itself needs CI to merge. Both halves of the condition are load-bearing: `push` and
`schedule` events carry no `pull_request` object at all, so the right-hand
comparison is empty there, and an expression written with only that half would
silently push every nightly onto hosted runners.

Three rules that follow, and none of them is optional:

- **Never introduce a `pull_request_target` that checks out the PR head.** That
  single pattern defeats the condition entirely, because
  `pull_request_target` runs with the base repository's permissions.
- **Approval-based gating is NOT the mechanism.** Approving a fork PR run is
  precisely what *executes* that fork's code. It stays on as belt and braces:
  **Settings → Actions → General → Fork pull request workflows** → "Require
  approval for all external contributors" (the default, first-time contributors
  only, is not sufficient for a public repo with a self-hosted runner).
- Keep the runners **repository-scoped**, not org-scoped, so no other repository
  can target the `gpu-amd` or `olo-ci` labels. (This account is a User, not an
  org, so runner groups are unavailable anyway — do not go looking for them.)

Never add a secret to these jobs. They need none.

## Bootstrapping the AMD golden baseline

`GoldenImageTests.cpp` uses `--olo-golden-vendor=<name>` to select a per-vendor
golden directory, so AMD output cannot clobber the NVIDIA baselines.

1. Land the EGL harness change; run the workflow via **Run workflow**.
2. The first run will fail on golden comparisons — expected, there is no
   `assets/tests/golden/amd/` yet.
3. Download the `gpu_amd_golden_diffs` artifact and **look at the PNGs**. Do not
   promote them unseen; a genuine AMD-vs-NVIDIA divergence and a broken headless
   context both present as "all goldens differ".
4. Once the images are confirmed correct, re-run with `--olo-golden-rebase`
   and commit the resulting `assets/tests/golden/amd/*.png`.

Perf baselines follow the same pattern with `--olo-perf-rebase`. Because
the box is dedicated rather than a shared hosted VM, these numbers are actually
stable enough to be worth trending — unlike hosted-runner perf data.

## The nightly runs in two shards

A full run of `gpu-conformance-amd.yml` is three jobs (#2106). `Fill the compiler cache for
both shards` builds first, so a cold build is paid once. Then two shards each build from that
cache and run half of the suite, side by side when both `olo-ci` slots are free.
`scripts/vulkan_scene_shards.py` gives each shard whole suites by the seconds in
`OloEngine/tests/amd_suite_weights.json`, and each shard fails unless it lists exactly its own
half. When one shard runs much longer than the other, measure the weights again from the
`gpu_amd_results_1` and `_2` artifacts. Take them from a run whose disk kept up: when small tests
that write a file (`AutomationPrefabCommandsTest`, `QuickSaveSlot`) take seconds instead of
milliseconds, another test is writing gigabytes, and every time in that run is too long. A test
that needs KESTREL's models or material library stages them with `StageFiles`
(`OloEngine/tests/TestStagedFiles.h`), which links them, and does not copy the 0.4 GB per case. A dispatch with a `gtest_filter` or a benchmark, and
the weekly showcase, are still one job.

Every job of this workflow stops at its start when less than 25 GB are free (enough for both
shards together), and at its end
removes what git does not track in its own checkout. Nothing cleans the rest of the machine.

## Rebaking the AMD twins from a branch

A branch that rebakes a golden under `assets/tests/{visual,golden}/` must rebake
its AMD twin (`<root>/amd/<same name>`) in the same PR. The PR checks compare
only the neutral image, so a stale twin makes the nightly fail after the merge.
The `vendor-golden-twins` pre-commit hook (`scripts/check_vendor_golden_twins.py`)
fails the PR's pre-commit job until the twin changes too (#1516; #1667 left 28 stale). Locally it only prints, so the branch can still be pushed for the rebake.

1. Push the branch, check the runner is idle and it is not between ~00:45 UTC
   and the end of the nightly (the workflow's concurrency group cancels a
   sibling run in either direction), then dispatch:

       gh run list --workflow=gpu-conformance-amd.yml --limit 2
       gh workflow run gpu-conformance-amd.yml --ref <branch> -f golden_rebase=true

   It runs the full nightly, two to three hours.
2. Download both artifacts, `gpu_amd_rebaked_baselines_1` and `_2`: one per shard,
   each with the images that shard's suites changed and a `rebake_record_<shard>.txt`. The
   rebake is complete when both records are there and both say `suite step: success` and
   `GPU tests actually ran: success`; an image count of 0 is then a real result. Without the
   second line's success the suite may have skipped every GPU test and still passed. Do not commit the records. A dispatch with a filter is one
   job and one artifact, without a number. Commit only the twins of the
   goldens your branch changed. Treat any other image that moved beyond its
   test's threshold as drift, and decide about it separately.
3. Look at each new twin beside its new neutral image: it must move the way the
   neutral one moved, and nothing else may change.
4. Dispatch again without `golden_rebase`; that run must be green.

A change that cannot reach the AMD run (a Vulkan-only image: the AMD nightly runs
GL only) is waived instead, with a line in
`scripts/vendor-golden-twin-waivers.txt` pinned to the golden's blob id.

## Troubleshooting

| Symptom | Cause |
|---|---|
| A Linux CI job queues forever | no `olo-ci` runner is online — `gh api repos/drsnuggles8/OloEngineBase/actions/runners`. There is no automatic hosted fallback for a same-repo PR: the `runs-on` expression chose this box before scheduling |
| `clang: command not found` on an `olo-ci` job | the CI provisioning was never run — `sudo bash scripts/setup-olo-ci-runners.sh` (§6) |
| A job fails here and its hosted rerun passes | read the job's `toolchain:` line rather than assuming. Both arms build with clang-23 since #1036, so the compiler is no longer an explanation — *unless* that line names a bare `clang++` instead of `/opt/llvm-23.1.0/bin/clang++`, which means the pin is not provisioned and a `::warning` above says so. A `::warning` about sanitizer runtimes means compiler-rt is missing, not that the version is wrong. See [self-hosted-linux-toolchain.md](self-hosted-linux-toolchain.md) |
| `undefined symbol: std::__stacktrace_impl::_S_current` at link | `libstdc++exp.a` is missing from the GCC install clang selected. Rocky's clang picks **gcc-toolset-15**, which omits it, while the base GCC 14 beside it has it. `OloEngine/CMakeLists.txt` globs the base dirs and links it explicitly — that fallback used to be GNU-only on the (backwards) premise that clang resolves it itself |
| A job is CANCELLED mid-build with no error, or "the self-hosted runner lost communication with the server" | the host rebooted. Two known causes, told apart by `journalctl -b -1` (the previous boot's last lines): a kernel update applied by `dnf-automatic-install.timer` in its 06:00–07:00 local slot (`shutdown -r +5` in the log; 2026-08-11, 08-14, 08-22), or a failed GPU runtime-PM wake (`amdgpu asic init failed` after a run of `SMU is resuming`; 2026-09-02 00:39, under the ASan test step, which killed both in-flight sanitizer jobs). `scripts/setup-olo-ci-host.sh` makes the timer skip a slot while a job runs and pins the GPU active so it never takes the wake path. The timer guard is BEST EFFORT: its `ExecCondition` runs once, before `dnf-automatic-install.service` starts, so a job picked up while dnf is already working is not seen and a kernel update's `shutdown -r +5` still lands on it. Before a planned update, drain the pool by hand — stop the `Runner.Listener` processes or mark the runners offline through the GitHub API, then restore afterward ([self-hosted-host-hygiene.md](self-hosted-host-hygiene.md) §1) Details: [self-hosted-host-hygiene.md](self-hosted-host-hygiene.md) |
| Cold builds despite the persistent caches | `~/.cache/olo` is owned by the wrong user, or the job took the hosted arm. The setup step logs the resolved cache dir |
| Preflight: `no /dev/dri/renderD128` | `amdgpu` not loaded, or the runner user lost `render` group |
| Preflight: `SOFTWARE RENDERER` | Mesa fell back to llvmpipe — check `MESA_LOADER_DRIVER_OVERRIDE`, driver install, and that the *software* EGL device wasn't selected |
| All GPU tests still skip | The EGL harness fallback is missing, or `--olo-gl-backend=egl` is not reaching the process |
| Failures that look like missing shaders | Job ran from the repo root instead of `OloEditor/` |
| Stale generated `.inl` failures | Workspace not wiped; the workflow's first step does this, but a manually-run build may not have |
