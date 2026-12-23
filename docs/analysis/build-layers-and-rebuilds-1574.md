# Engine layers and what builds cost (#1574)

Cut rebuilds and link steps first, and layer the engine afterwards. On this machine the build lock
is held by compiling after a header change, by Release code generation and by test discovery, not
by the cycle between the engine archives. The cycle sets the link's memory, and removing it takes
weeks.

Measured on 2026-12-22 at `fc5f5dfa4` (i7-14700KF, 64 GiB, clang-cl/LLVM 23.1, ccache 4.13.6) from
existing build trees, ninja's own files and `.git/olo-build-metrics.jsonl`. Nothing was built for
this document. `scripts/build_graph_report.py` gives the reference table, the header ranking and the
price of a cut. The layer table uses the same object graph, with directories assigned by hand.

## Where the build lock's time goes

2026-11-22 to 12-22: 3,494 builds held the lock for 396 hours, and builds waited 274 hours for it.
`OloEngine-Tests` took 296 of the 396 hours. Of its 1,547 successful builds, 415 ran longer than ten
minutes and used 199 hours.

- **Most commits rebuild almost nothing, and a few rebuild everything.** The median commit since
  2026-11-08 compiles 4 objects. The 23 % that compile more than 500, because they touch a widely
  included header, cause 90 % of all compiled objects.
- **A Release link generates code.** The archives are ThinLTO bitcode, so an `OloEngine-Tests` link
  took 225 s on a free machine (#1386) and 314-416 s in this week's logs.
- **A Debug test link step takes 64-180 s.** The linker needs about 15 s of that on a free machine
  (#1386), and test discovery 37-65 s.

## Ranking

Savings are lock hours per 30 days at the December rate.

| Step | Effort | Link memory | Lock hours saved | Basis |
|---|---|---|---|---|
| Discovery with CMake's text parser (**done here**) | hours | none | 11-23 | 1,368 test builds over 60 s, 30-60 s each |
| Worktree paths out of the test definitions (**done here**) | 1 day | none | up to 25 | 141 first test builds in a worktree, about 11 min each when the objects are cached |
| ThinLTO cache (**done here**) | hours | 14.1 instead of 20.9 GiB after an edit | not derived; 163 s per link after an edit | 977 Release builds under 10 min held 73 h; their floor is the link |
| Two includes out of `Components.h` (**done here**) | 1 day | none | about 20 | 11.8 % fewer objects compiled by the same commits |
| Each further header cut below | about 1 day | none | 3-5 | 2-3 % fewer objects each |
| Test binary for the 436 light test files | 1 week, and CI's shards | large, for that binary | a few | helps only when nothing else is built |
| KESTREL engine subset | weeks | none | none | the game uses `Scene`, so it needs the whole cycle |
| Layering | many weeks | bottom layers only | none directly | see below |

Layering does not shorten compiles. Its value is a smaller link for tests of the lower layers, and
link memory low enough that more builds could run at once.

## References between the archives

Debug, `llvm-nm`: symbols a part uses that only the other part defines (2026-10-09 values at
`b7f0b07e0` in brackets).

| from | to | symbols | objects |
|---|---|---:|---:|
| core | renderer | 211 (178) | 62 (53) |
| core | content | 117 (86) | 75 (63) |
| renderer | content | 49 (42) | 17 (17) |
| renderer | core | 308 (224) | 343 (315) |
| content | core | 779 (644) | 103 (91) |
| content | renderer | 339 (285) | 34 (30) |

Every symbol count grew in ten weeks. At object level there is one cycle of **482 of 886 objects, 1.8 of
2.3 GiB**. Any object that reaches it needs about 772 engine objects, and no single object shrinks
it by more than 67 when removed (`Scene.cpp`, then `RenderPipeline.cpp`). Of the 1,296 test
objects, 860 need nearly the whole engine and **436 need fewer than 60 engine objects today**.

Causes of the back-edges:

- **Systems call Scene,** 47 core objects in all. Fifteen of them only add or remove a component:
  `Entity::AddComponent<T>` calls `Scene::OnComponentAdded<T>`, which `Scene.cpp` defines.
- **Static state in a high class:** `RenderCommand::s_RendererAPI` (24 core objects) and the
  `AssetManager` functions (19).
- **Systems that own their GPU half:** Terrain (19 objects), Particle, Fluid, Snow, Video.
- **`Scene.cpp` refers to 211 other engine objects,** most of the systems among them.

## Target layers

A directory is the unit. The order below leaves 112 objects with an upward reference:

| Layer | Contents | Objects | MiB | Objects that refer upward |
|---|---|---:|---:|---:|
| foundation | Core, HAL, Memory, Threading, Task, Math, Templates, Windows platform | 66 | 41 | 6 |
| device | RHI, buffers, textures, shaders, OpenGL, Vulkan | 120 | 173 | 44 |
| assets | Asset, Serialization, Project, Localization, Audio, Video | 90 | 228 | 20 |
| renderer | passes, render graph, Terrain, Particle, Groom, Fluid, Animation | 384 | 573 | 25 |
| world | Scene, components, SaveGame | 33 | 323 | 8 |
| systems | Gameplay, AI, Physics3D, Networking, UI, Dialogue | 143 | 290 | 5 |
| scripting | C#, Lua, visual scripts | 30 | 697 | 4 |
| app | Application, ImGui, Debug, Server, Build, Steam | 20 | 40 | 0 |

Cheapest first:

1. **Place two helpers lower.** `GetGlobalPerformanceProfiler` (used by 20 lower objects) belongs in
   the foundation and `FrameResourceManager` (13) in the device layer.
2. **Close the foundation.** Six objects remain: `UserSettings`, `InputActionManager`,
   `LaunchTimeline`, `WindowsWindow`, `WindowsInput` and `WindowsPlatformUtils`. `Application.cpp`
   moves to the app layer.
3. **Hand lower code what it uses of the application** (window, time scale, headless, close) through
   an interface instead of `Application::s_Instance` (11 objects).
4. **Register systems and component hooks with Scene.** The native game module already registers
   its systems this way. This is the large step: 180 of the 616 upward symbols are world to systems.

When step 2 is done, foundation becomes its own archive with an ADR, and the check becomes a link:
a program that force-loads the layer's archive and only the archives below it fails on a new
upward reference. Until then the structure has not changed, so there is no ADR.

## What this branch changed

**Worktree paths out of the test definitions.** Seven definitions on `OloEngine-Tests` held absolute
paths. ccache's direct lookup hashes the command line, so no test object from another worktree was a
direct hit, and the 139 files that expand one were compiled in every worktree. In fresh worktrees
whose engine objects came from the cache in 0.4 s each:

| Test files | Objects | Median each | Sum |
|---|---:|---:|---:|
| expand a path | 139-140 | 11.7-14.3 s | 1,602-1,993 s |
| do not | 1,149-1,157 | 1.9-2.4 s | 2,299-3,063 s |

With 6 jobs that was about 840 of the 987 s of one worktree's first test build. The same file
compiled from two worktrees with the real flags: 1.24 s with the definitions (preprocessed hit),
0.23 s without (direct hit); three files that expand a path missed. The paths are now functions in
`TestPaths.cpp`, the only file compiled with them. The configure step refuses a target definition
that names the worktree, and `Kestrel-Tests` follows the same rule through `TEST_MAIN`.

Measured on the finished branch (Ryzen 9 9955HX, 32 GB, ccache 4.14.4): a second worktree at the same commit
built `OloEngine-Tests` Debug from nothing in **165 s** with 4 jobs. Of 2,298 cacheable compiles 2,295 were
direct hits, none was a preprocessed hit and 3 missed.

**A C++23 flag the cache accepts.** ccache 4.14.4 refuses `-clang:-std=c++23`, CMake's spelling for
clang-cl, so a machine with that version cached no engine object at all. The branch uses
`-std:c++23preview`, the same standard, and warns at configure time when the cache refuses it
([details](../agent-rules/compiler-cache-uncacheable-compiles.md)).

**Discovery with the text parser.** The three `gtest_discover_tests` calls took 35-65 s per link and
now take 4-5 s. Their output is identical except for the source lines an IDE would jump to.

**ThinLTO cache.** lld-link reuses a module's native object while its bitcode, imports and flags are
unchanged. In a five-file link one edited file added one cached object, and the code matched a link
without the cache. The Release link of `OloEngine-Tests` on the laptop above, one run each:

| Link | Time | Peak memory |
|---|---:|---:|
| without the cache | 212 s | 20.9 GiB |
| filling an empty cache | 253 s | 18.3 GiB |
| one `.cpp` edited | 49 s | 14.1 GiB |
| the edit undone | 13 s | 13.8 GiB |

The cache of this tree takes 1.4 GB, so the 8 GB limit is ample.

**Two includes out of `Components.h`.** `FoliageRenderer.h` (30 commits in six weeks) and
`SoundGraphSound.h` (which brings in `AssetManager.h` and `Application.h`) each reached about 730
objects for one `Ref` member. The two components' special members moved to their `.cpp` files. The
commits since 2026-11-08 would have compiled 293,937 objects instead of 333,397. Three source files
needed an include of their own.

## Next header cuts

Objects the same commits would not have compiled, after this branch. Files a live worktree was
editing on 2026-12-22 are marked: leave those until it has merged.

| Saved | Cut |
|---:|---|
| 8,063 | `QualityTiering.h` includes `ShadowMap.h` for `ShadowSettings`: move that struct to its own header. **Live: #2165, #2168** |
| 7,227 | `ShadowMap.h` includes `VirtualShadowMap.h`: hold it by pointer, move its settings struct out |
| 6,927 | `Scene.h` includes `GroomStrandRequest.h`: forward-declare. **Live: #1756, #2106, #2161, #2165** |
| 6,544 | `EnvironmentMap.h` includes `ReflectionProbeDistanceField.h` for one `Ref` |
| 6,397 | `Components.h` includes `TerrainVirtualTexture.h` for one `Ref` |
| 5,698 | `Components.h` includes `ParticleSystem.h`: the component holds it by value |

`Scene.h` itself (53 commits, 799 objects) and `ShaderBindingLayout.h` (21 commits, 1,247 objects)
stay the most expensive headers. Splitting `ShaderBindingLayout.h` by binding owner is worth its own
issue, because every new binding edits it.

## Limits

- Compile times come from the last run in each tree and include contention. Counts of objects do not.
- The include graph ignores `#if`. It agrees with ninja's recorded dependencies on 99.7 % of
  486,195 pairs.
- A commit stands for a rebuild. Uncommitted edits, which nobody records, rebuild more often.
- The shared compiler cache is full at 100 GB and keeps objects for about four days. A larger one
  would help only worktrees older than that.
