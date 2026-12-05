# OloEngine

[![Windows](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/Windows.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/Windows.yml)
[![Sanitizers](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/asan.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/asan.yml)
[![GPU Conformance (AMD, self-hosted)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/gpu-conformance-amd.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/gpu-conformance-amd.yml)
[![Cross-Vendor Conformance](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/cross-vendor.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/cross-vendor.yml)
[![Fuzz Smoke](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/fuzz.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/fuzz.yml)
[![SonarCloud Scan](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/SonarCloud.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/SonarCloud.yml)
[![Pre-commit checks](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/pre-commit.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/pre-commit.yml)

**OloEngine** is a cross-platform (Windows / Linux) C++23 interactive-application and rendering engine. It started as a follow-along of [Hazel](https://github.com/TheCherno/Hazel/) but has since grown well past that scope into a full ECS-driven engine with a physically-based OpenGL 4.6 renderer, 2D/3D physics, dual C#/Lua scripting, networking, navigation, procedural terrain and environmental systems, a gameplay/AI stack, and an ImGui editor.

## Screenshots

Metallic and dielectric PBR spheres (a roughness sweep) reflecting a procedural star-nest sky:

![PBR materials reflecting a procedural sky](assets/pbr_materials.png)

| PBR model | Animated models | 3D physics | FFT ocean |
| --- | --- | --- | --- |
| ![PBR model](assets/pbr_model.png) | ![Animated models](assets/animated_models.png) | ![3D physics](assets/3d_physics.png) | ![FFT ocean](assets/fft_ocean.png) |

## Table of contents

- [Repository layout](#repository-layout)
- [Getting started](#getting-started)
- [Building & running](#building--running)
- [Features](#features)
- [Testing](#testing)
- [Continuous integration](#continuous-integration)
- [Tooling](#tooling)
- [Dependencies](#dependencies)
- [Code style & pre-commit hooks](#code-style--pre-commit-hooks)
- [Documentation](#documentation)
- [Influences & references](#influences--references)
- [License](#license)

## Repository layout

| Target / directory | What it is |
| --- | --- |
| `OloEngine/` | The engine static library (`OloEngine`). All subsystems live under `src/OloEngine/<Subsystem>/`; platform glue under `src/Platform/`. |
| `OloEditor/` | ImGui-based editor (`OloEditor`). Panels under `src/`, engine assets under `assets/`, the engine's sample project under `SandboxProject/`, and KESTREL under `KestrelProject/`. [Selecting a project](docs/ops/build.md#selecting-a-project) |
| `OloRuntime/` | Standalone game runtime (`OloRuntime`) that loads what the editor builds. |
| `OloServer/` | Headless dedicated server (`OloServer`) — the one target that also runs on WSL2. |
| `OloEngine-ScriptCore/` | C# scripting API library, built with `dotnet build` under any generator; C# scripting runs on Windows only. |
| `OloEngine-LuaScriptCore/` | Lua scripting core (all platforms). |
| `OloEngine/tests/` | GoogleTest suite (`OloEngine-Tests`). |
| `tools/` | Build-time tooling, notably `OloHeaderTool` (code generation — see [Tooling](#tooling)). |
| `docs/` | Design docs, ADRs, build/testing guides, and agent rules — see [Documentation](#documentation). |

## Getting started

**Supported platforms**

- **Windows** — Visual Studio 2026 (the default `msvc` preset) or Visual Studio 2022.
- **Linux** — GCC 14+.
- **WSL2** — can compile every target and run `OloServer`, but **not** `OloEditor`: WSL2's software renderer only exposes OpenGL 4.5, and the editor requires a native OpenGL 4.6 GPU.

**Requirements**

- **CMake 4.2+** — required by `CMakePresets.json` (the `msvc` preset's `Visual Studio 18 2026` generator only exists in 4.2+). The root `CMakeLists.txt` itself only requires 3.27, so a plain `cmake -B build -G "Visual Studio 17 2022"` still works without presets.
- **Python 3.10+** with the `jinja2` package (needed to build glad2).
- **Vulkan SDK** — for SPIR-V shader compilation. On Windows, Debug builds also need its optional Debug libraries component: [docs/ops/build.md](docs/ops/build.md#vulkan-sdk-debug-libraries).
- **nasm and GNU make** — needed on Windows to build FFmpeg for the video backend (`OLO_VIDEO_FFMPEG`, on by default; `-DOLO_VIDEO_FFMPEG=OFF` skips it). Install [Strawberry Perl](https://strawberryperl.com/), which puts both on `PATH`; the bash comes from Git for Windows. Setup: [docs/ops/build.md](docs/ops/build.md#ffmpeg-build-tools-nasm-and-gnu-make).
- **PowerShell 7** (`pwsh`) on Windows — the repo's scripts and build lock run under it: `winget install Microsoft.PowerShell`.
- **For the `dev-cached` / `clangcl` presets** — Visual Studio's "C++ Clang tools for Windows" and "C++ CMake tools for Windows" components, a Visual Studio developer shell to configure from, and ccache: [docs/ops/build.md](docs/ops/build.md#ninja-presets-dev-cached-clangcl).
- **Steamworks SDK** — *optional*, and **you must download it yourself**: its licence forbids redistribution, so it is neither in this repo nor available through vcpkg. Needed only to work on Steam features (achievements, Steam Cloud, rich presence/overlay). Steam support is **auto-detected**: `OLO_WITH_STEAM` turns on when `STEAMWORKS_SDK_ROOT` points at a real SDK (a `public/steam` directory) and stays off otherwise — so without the SDK everything builds, runs and tests exactly as before, and with it installed you get the Steam path without passing a flag. The SDK itself is free — an ordinary Steam account and the Steamworks SDK Access Agreement, not the $100 Steam Direct publishing fee. Setup: [docs/ops/build.md](docs/ops/build.md#steamworks-sdk-optional--you-must-obtain-it-yourself).

**Clone**

```sh
git clone https://github.com/drsnuggles8/OloEngineBase
```

Most third-party dependencies are resolved from the [`vcpkg.json`](vcpkg.json) manifest and built once into vcpkg's machine-global binary cache, so a second worktree restores them in seconds instead of recompiling (issue #773). **`VCPKG_ROOT` must point at a bootstrapped vcpkg clone** — see [docs/ops/build.md](docs/ops/build.md#vcpkg-one-time-per-machine); a configure without it fails with a pointer there. A handful of dependencies are still fetched at configure time via `FetchContent`/CPM into `OloEngine/vendor/` (**never edit that directory — a CMake reconfigure wipes it**). CMake also creates the `build/` directory with the generated solution files.

## Building & running

CMake presets ([`CMakePresets.json`](CMakePresets.json)):

| Preset | Generator / build dir | Purpose |
| --- | --- | --- |
| `msvc` | Visual Studio 18 2026 → `build/` | Primary, default build dir |
| `clangcl` | Ninja Multi-Config → `build-clang/` | clang-cl warnings with the MSVC ABI |
| `clangcl-asan` | Ninja Multi-Config → `build-clang/` | Adds AddressSanitizer |

```powershell
# Generate the Visual Studio solution
scripts\Win-GenerateProjectVS2026.bat        # or Win-GenerateProjectVS2022.bat

# Build a target
cmake --build build --target OloEditor       --config Debug --parallel
cmake --build build --target OloEngine-Tests --config Debug --parallel
cmake --build build --target OloRuntime      --config Debug --parallel
cmake --build build --target OloServer       --config Debug --parallel

# ClangCL (configure once, then build)
cmake --preset clangcl
cmake --build build-clang --target OloEngine-Tests --config Debug --parallel
```

> **Working directory matters.** `OloEditor`, `OloRuntime`, and `OloServer` resolve assets, shaders, and Mono assemblies relative to `OloEditor/`. Always run them with `cwd = OloEditor/`. The VS Code tasks already do this.

**VS Code users** — predefined tasks in [`.vscode/tasks.json`](.vscode/tasks.json) wrap all of the above: `build-oloeditor-debug`, `run-oloeditor-debug`, `build-tests-debug`, `run-tests-debug`, `configure-clangcl`, etc. Run them from the Command Palette (`Ctrl+Shift+P` → *Tasks: Run Task*).

**CLion users** — open the repo folder, let CLion configure the CMake project, then set the working directory of the `OloEditor` run configuration to the `OloEditor/` folder.

The full per-OS build matrix (including Linux and WSL specifics) lives in [docs/ops/build.md](docs/ops/build.md).

## Features

### Core engine
- **Entity-Component-System** built on EnTT under a UUID-keyed `Entity` wrapper. The hottest update loops use EnTT owning groups for packed iteration.
- **Deterministic gameplay scheduler** — per-tick systems declare their read/write data flow and the execution order is derived by topological sort, with optional worker-thread parallelism (audited per system) and a physics-shadow phase that steps the physics world alongside game-thread systems.
- **Multi-threaded asset system** — async loading with hot-reload via filewatch; typed retrieval through `AssetManager`.
- **Dual scripting** — C# via Mono (Windows) and Lua via Sol2 (all platforms), with generated bindings.
- **YAML serialization** — scenes, entities, and prefabs. Trivial component (de)serialization, the ECS component tuple, save-game capture/restore lists, and add/remove handlers are all **code-generated** from the component definitions (see [Tooling](#tooling)), so most new components round-trip with zero hand-written glue.
- **Save games** — component-level snapshot/restore with a versioned binary archive format.
- **Custom memory management, threading, and task systems** — custom allocators, RAII resources, a job/task scheduler, and async primitives.

### Rendering
- **Modern OpenGL 4.6** with Direct State Access and SPIR-V shader compilation.
- **Stateless, layered, multi-threaded command queue** ([Molecular Matters' design](https://blog.molecular-matters.com/2014/11/06/stateless-layered-multi-threaded-rendering-part-1/)) driven by a render-graph.
- **Physically-based rendering** — metallic-roughness workflow, image-based lighting (IBL).
- **Deferred + forward paths** with Hi-Z GPU occlusion culling and LOD.
- **Post-processing & advanced lighting** — SSAO, SSR, SSGI, contact shadows, all shadow types (incl. PCSS), TAA, volumetric fog + god rays, screen-space decals, order-independent transparency, and FSR/CAS upscaling.
- **Unified 2D/3D pipeline** — sprites and 3D meshes through one renderer.
- **Skeletal animation** — Assimp-imported skeletons, animation graphs and state machines, additive layers, and humanoid retargeting; secondary motion via spring bones and cloth.
- **GPU-driven particles** — compute-based particle simulation.
- **Real-time particle fluids** — GPU Position-Based Fluids solver (compute spatial hash + density-constraint solve) with screen-space fluid rendering, deterministic CPU fallback, and two-way Jolt rigid-body coupling.

### Physics
- **3D** — Jolt Physics for rigid bodies, joints, characters, and vehicles.
- **2D** — Box2D for 2D mechanics.
- **Custom collision layers** for flexible filtering and detection.

### Environmental & world systems
- **Procedural terrain** generation with GPU-driven quadtree LOD, and optional **virtual texturing** — a feedback-driven page cache that moves the splat blend off the per-pixel path.
- **Water / FFT ocean** rendering.
- **Weather & environment** — wind, snow (with deformation), and precipitation systems.
- **Streaming volumes**, light-probe volumes, fog volumes, and navigation-mesh bounds as scene-level authored data.

### Gameplay, AI & narrative
- **AI** — GOAP planner / action system and a perception system (sight / sound / awareness).
- **Navigation** — Recast/Detour nav-mesh generation with nav agents.
- **Dialogue & quests**, plus a **localization** system driving `LocalizedTextComponent`.
- **Cinematic sequencer** — timeline-driven cutscenes.

### Networking
- Reliable UDP transport over GameNetworkingSockets, with encrypted transport (libsodium) and a protobuf wire format for snapshots / RPC. `OloServer` provides the headless dedicated-server target.

### Audio & video
- **3D spatial audio** (miniaudio) with source/listener ECS components and a SoundGraph / MetaSounds-style audio-graph.
- **Video playback** component.

### UI system
- **ECS-based UI** — Canvas, RectTransform, Panel, Text, Image, Button, Slider, Checkbox, Toggle, Progress Bar, Input Field, Dropdown, Scroll View, Grid Layout, WorldAnchor, and more.
- **Anchor layout** — RectTransform-style anchoring, pivots, and auto-layout via grid containers; works in both 2D and 3D.
- **Editor integration** — a "Create UI" menu, per-component property panels, and editor-time preview.
- **Full C# and Lua bindings** for every UI component.

### Editor & debugging
- **ImGui editor** — scene hierarchy, content/asset browser with drag-and-drop, gizmos and transform tools, and real-time scene manipulation.
- **Play-in-editor** — snapshot/restore around Play/Simulate.
- **Profiling** — Tracy integration plus custom renderer profiler and GPU/CPU memory tracking.
- **Read-only MCP diagnostics server** — inspect a live editor frame (screenshots, camera control, intermediate render targets, shader errors) from an external tool. See [docs/guides/mcp-diagnostics-server.md](docs/guides/mcp-diagnostics-server.md).

## Testing

The suite (`OloEngine-Tests`, GoogleTest) spans **two independent axes**:

1. A **renderer testing pyramid** (L1–L11 plus plumbing / culling-LOD / shader-pipe / integration layers) covering pixels, GL state, and shader math — including screenshot-based visual-regression tests that gate GPU-equipped runs and skip cleanly when no OpenGL 4.6 context is present.
2. A **Functional / cross-subsystem axis** (`"Functional"` tag) driving real `Scene::OnUpdateRuntime` ticks across Animation × Physics × Scripting × Networking × Audio × Asset × Nav × Save-game × Gameplay × AI seams.

```powershell
# Run everything, or a single test
build\OloEngine\tests\Debug\OloEngine-Tests.exe
build\OloEngine\tests\Debug\OloEngine-Tests.exe --gtest_filter=SuiteName.TestName
```

The rationale, per-layer reference, classification rules, and anti-patterns live in [docs/testing.md](docs/testing.md) and [docs/agent-rules/testing-architecture.md](docs/agent-rules/testing-architecture.md).

## Continuous integration

### Per-PR and per-push

These gate every change and run on GitHub-hosted runners.

| Workflow | Status | Covers |
| --- | --- | --- |
| [Windows](.github/workflows/Windows.yml) | [![Windows](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/Windows.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/Windows.yml) | MSVC build + full suite via CTest |
| [Sanitizers](.github/workflows/asan.yml) | [![Sanitizers](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/asan.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/asan.yml) | ASan (Windows/clang-cl), ASan+LSan / UBSan / TSan (Linux/Clang) |
| [SonarCloud Scan](.github/workflows/SonarCloud.yml) | [![SonarCloud Scan](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/SonarCloud.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/SonarCloud.yml) | Static analysis (see [sonarqube-review-alignment.md](docs/agent-rules/sonarqube-review-alignment.md)) |
| [Pre-commit checks](.github/workflows/pre-commit.yml) | [![Pre-commit checks](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/pre-commit.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/pre-commit.yml) | Formatting, YAML, test-catalogue classification |

### Scheduled

Cron times are **UTC** — GitHub's scheduler does not observe DST, so local times shift by an hour across the year. Every one of these is also `workflow_dispatch`-able from the Actions tab. Scheduled runs may start tens of minutes late under load.

| Workflow | Status | Cadence (UTC) | Runs on | Covers |
| --- | --- | --- | --- | --- |
| [GPU Conformance (AMD)](.github/workflows/gpu-conformance-amd.yml) | [![GPU Conformance (AMD, self-hosted)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/gpu-conformance-amd.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/gpu-conformance-amd.yml) | nightly 00:47 | **self-hosted** Linux / AMD Navi 10 | The renderer's visual, golden and perf layers against a **real GPU** — they skip everywhere else. See [self-hosted-gpu-runner.md](docs/ops/self-hosted-gpu-runner.md) |
| [Cross-Vendor Conformance](.github/workflows/cross-vendor.yml) | [![Cross-Vendor Conformance](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/cross-vendor.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/cross-vendor.yml) | nightly 03:47 | GitHub-hosted Windows | L1/3/5/6/8 against Mesa **llvmpipe** (software) |
| [Fuzz Smoke](.github/workflows/fuzz.yml) | [![Fuzz Smoke](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/fuzz.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/fuzz.yml) | nightly 04:13 | GitHub-hosted Windows | Parser / deserializer fuzzing |
| [Flaky repro (#281)](.github/workflows/flaky-repro-281.yml) | [![Flaky repro (#281)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/flaky-repro-281.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/flaky-repro-281.yml) | nightly 07:00 | GitHub-hosted Windows | Repeat-runs a known-flaky test to hunt issue #281 |
| [Video (FFmpeg backend)](.github/workflows/video-ffmpeg.yml) | [![Video (FFmpeg backend)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/video-ffmpeg.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/video-ffmpeg.yml) | weekly, Mon 06:00 | GitHub-hosted matrix | `OLO_VIDEO_FFMPEG=ON` build + decode tests |
| [reflection-status-check](.github/workflows/reflection-status-check.yml) | [![reflection-status-check](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/reflection-status-check.yml/badge.svg?branch=master)](https://github.com/drsnuggles8/OloEngineBase/actions/workflows/reflection-status-check.yml) | monthly, 1st 09:07 | GitHub-hosted Linux | Reminder to re-check C++26 reflection toolchain support |

**Hardware-GPU vendor coverage** is AMD-only. The goldens in `assets/tests/golden/` are baselined on NVIDIA, but only ever from a developer machine — there is no NVIDIA or Intel CI. llvmpipe is a third *software* implementation, not a second vendor, so it catches spec-compliance drift rather than driver divergence.

## Tooling

**OloHeaderTool** ([`tools/OloHeaderTool/`](tools/OloHeaderTool/)) scans `OloEngine/src/` and generates, at build time (via the `GenerateBindings` target):

- C++ and C# scripting bindings from `OLO_PROPERTY` annotations.
- The ECS `AllComponents` type list, the save-game capture/restore lists, the `OnComponentAdded`/`OnComponentRemoved` no-op handlers, and per-component scene serialize/deserialize blocks — all derived from the `struct *Component` definitions.

This collapses what used to be several hand-maintained, easy-to-forget touch-points into codegen: an all-trivial component now round-trips through scenes, save-games, and scripting with little or no hand-written glue. See [`CLAUDE.md`](CLAUDE.md) for the exact contract when adding or changing a component.

## Dependencies

Most dependencies come from the [`vcpkg.json`](vcpkg.json) manifest, pinned as a whole by its
`builtin-baseline` registry commit and built into vcpkg's binary cache. The ones marked **(in-tree)**
below are still fetched via `FetchContent`/CPM into `OloEngine/vendor/`, each for a specific reason
documented in that file's header comment — briefly: sol2 and Lua are pinned to a tested pair, stb's port is ~2 years behind on an
image decoder, ImGuizmo's port would drag in a second Dear ImGui, and the single-header /
forked / generator-driven ones have no port at all.
OpenUSD and FFmpeg have their own build paths (see [CLAUDE.md](CLAUDE.md)).

**Core** — [entt](https://github.com/skypjack/entt) (ECS) · [glm](https://github.com/g-truc/glm) (math) · [spdlog](https://github.com/gabime/spdlog) (logging) · [yaml-cpp](https://github.com/jbeder/yaml-cpp) (serialization) · [nlohmann/json](https://github.com/nlohmann/json) (tools / IPC) · [choc](https://github.com/Tracktion/choc) (utilities, **in-tree**) · [atomic_queue](https://github.com/max0x7ba/atomic_queue) (lock-free MPMC queue) · [meshoptimizer](https://github.com/zeux/meshoptimizer)

**Rendering** — [glad](https://github.com/Dav1dde/glad) (**in-tree**) · [glfw](https://github.com/glfw/glfw) · [assimp](https://github.com/assimp/assimp) · [stb](https://github.com/nothings/stb) (**in-tree**) · [zlib](https://www.zlib.net/)

**Physics** — [Jolt Physics](https://github.com/jrouwe/JoltPhysics) (3D) · [box2d](https://github.com/erincatto/Box2D) (2D)

**Networking** — [GameNetworkingSockets](https://github.com/ValveSoftware/GameNetworkingSockets) · [libsodium](https://doc.libsodium.org/) · [protobuf](https://github.com/protocolbuffers/protobuf)

**Navigation** — [recastnavigation](https://github.com/recastnavigation/recastnavigation)

**Audio** — [miniaudio](https://github.com/mackron/miniaudio)

**Scripting** — [sol2](https://github.com/ThePhD/sol2) (**in-tree**) · [lua](https://www.lua.org/) (**in-tree**) · **Mono** (C# runtime, manually integrated)

**UI & editor** — [imgui](https://github.com/ocornut/imgui) (**in-tree**) · [imguizmo](https://github.com/CedricGuillemet/ImGuizmo) (**in-tree**)

**Development & profiling** — [tracy](https://github.com/wolfpld/tracy) · [googletest](https://github.com/google/googletest) · [filewatch](https://github.com/ThomasMonkman/filewatch) (**in-tree**)

## Code style & pre-commit hooks

We enforce a small set of formatting rules via [`pre-commit`](https://pre-commit.com/):

```sh
python -m pip install --user pre-commit
pre-commit install                 # enable the git hook (run in the repo root)
pre-commit run --all-files         # optional: apply across the whole repo
```

Included hooks: `trailing-whitespace`, `end-of-file-fixer`, and `clang-format` for C/C++ (uses the repo-root `.clang-format`). An `.editorconfig` mirrors the whitespace rules for editors. The hooks ignore `vendor/`, `build/`, and IDE metadata folders. A GitHub Action runs `pre-commit` on every push and PR.

## Documentation

Everything under [`docs/`](docs/) — start at [docs/README.md](docs/README.md) for the full index. Highlights:

- [docs/ops/build.md](docs/ops/build.md) — full Windows / Linux / WSL build matrix.
- [docs/testing.md](docs/testing.md) — the canonical testing opinion doc.
- [docs/guides/](docs/guides/) — subsystem how-tos (AI/GOAP, perception, terrain, UI, localization, cinematics, video, MCP diagnostics).
- [docs/adr/](docs/adr/) — architecture decision records.
- [`CLAUDE.md`](CLAUDE.md) — contributor/agent playbook: build, test, and the component cross-binding contract.

## Influences & references

- [Hazel](https://github.com/TheCherno/Hazel) — the foundation this engine started from (The Cherno's game-engine series).
- [Lumos](https://github.com/jmorton06/Lumos) — ideas for the OpenGL renderer and engine architecture.
- [Arc](https://github.com/MohitSethi99/ArcGameEngine) — ideas for the audio engine.
- [Molecular Matters Blog](https://blog.molecular-matters.com/2014/11/06/stateless-layered-multi-threaded-rendering-part-1/) — the multi-threaded render command queue architecture.

## License

The engine and the rest of this repository are licensed under the [BSD 4-Clause License](LICENSE).

**KESTREL is not.** Everything under [`OloEditor/KestrelProject/`](OloEditor/KestrelProject/) is proprietary, all rights reserved: see [its LICENSE](OloEditor/KestrelProject/LICENSE). It is public to read, not to reuse.
