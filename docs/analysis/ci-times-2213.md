# Where CI time went in December 2026, and what changed (#2213)

A pull request waited five hours for its Windows and sanitizer results. Two things caused most of
it: compiler caches on Linux that served almost nothing, and a hosted runner pool that was full.
This page has the measurements, the first set of fixes, what is still open, and the decisions that
belong to the owner.

`python scripts/ci_times.py <first day> <last day> --phases --cache <dir>` prints the tables again.
Use it for the "after" column too, so that both sides count the same way.

## Before: 2026-12-19 to 2026-12-23, 1418 finished runs

| Workflow, on a pull request | Successful runs | Median | 90 % | Longest | After |
|---|---:|---:|---:|---:|---|
| Sanitizers | 36 | 312 min | 777 min | 928 min | open |
| Windows | 45 | 299 min | 511 min | 668 min | open |
| Vulkan Software Conformance (nightly; no pull request run finished) | 3 | 327 min | 355 min | 355 min | open |
| Steam (stub SDK) | 94 | 106 min | 225 min | 345 min | open |
| Vulkan OFF | 44 | 84 min | 160 min | 278 min | open |
| ClusterFuzzLite PR | 67 | 82 min | 156 min | 284 min | open |
| SonarCloud Scan (master push) | 5 | 218 min | 320 min | 320 min | open |

What the time inside a job is spent on, for the six slowest workflows of #2213. Successful jobs of
the complete days 2026-12-19 to 2026-12-22, medians in minutes. The event is the pull request, except
for SonarCloud (push) and Vulkan Software Conformance (nightly):

| Workflow | Job | Jobs | Queue | Setup | Compile | Link | Tests | Other | Compiler cache hits (lowest to highest) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---|
| Windows | `build` | 56 | 12 | 8 | 196 | 6 | 3 | 1 | 56 % (2-96) |
| Windows | test shards (3) | 138 | 26 | 1 | | | 4 | 0 | |
| Sanitizers | ASan Windows build | 56 | 21 | 7 | 132 | 1 | 0 | 0 | 60 % (3-100) |
| Sanitizers | UBSan Linux | 50 | 34 | 7 | 85 | 0 | 28 | 1 | 0 % (0-0) |
| Sanitizers | TSan Linux | 61 | 29 | 8 | 77 | 1 | 0 | 1 | 16 % (0-58) |
| Sanitizers | ASan + LSan Linux | 57 | 29 | 8 | 77 | 1 | 0 | 1 | 6 % (1-27) |
| Sanitizers | ASan Windows shards (4) | 182 | 44 | 1 | | | 10 | 0 | |
| Sanitizers | UBSan shards (4) | 140 | 64 | 6 | | | 16 | 0 | |
| Sanitizers | TSan shards (4) | 173 | 49 | 6 | | | 32 | 0 | |
| Sanitizers | ASan + LSan shards (4) | 138 | 54 | 6 | | | 26 | 0 | |
| Vulkan Software Conformance | lavapipe (2 shards) | 6 | 20 | 6 | 18 | 7 | 95 | 1 | 100 % (52-100) |
| SonarCloud Scan | `build` | 3 | 0 | 6 | 36 | 16 | 0 | 126 (the scan) | none: the build wrapper has to see every compile |
| Vulkan OFF | build | 42 | 0 | 1 | 78 | 0 | 0 | 0 | 3 % (1-15) |
| Steam (stub SDK) | build and test | 70 | 22 | 7 | 56 | 0 | 0 | 0 | 3 % (3-5) in the 3 jobs on our machines, the other 67 had no cache |

"Compile" runs from the first to the last compile line of the build steps and "Link" is the rest of
those steps, so libraries linked in between count as compiling. A build of both the engine and
KESTREL is one row; its cache figure is the engine's where the log separates them. On our own
machines the figure is the change of counters another job may have used at the same time; from this
pull request on, each job logs its own.

The lavapipe nightly was warm on these days because it takes the Windows cache. When that has nothing
for it, it compiles everything: 74 hits of 2296 and 241 minutes on 2026-12-23.

Runner load of the runs created on the same four days, for each pool from its first job to its last,
every attempt of a rerun included: 19 or more of the 20 hosted slots were busy 75 % of the time, 48 % of
all hosted minutes were pull request sanitizers, and 37 % were spent in cancelled runs, mostly because a
newer push replaced them. The two self-hosted machines ran 1.2 jobs at once on average, more than half
of that Vulkan OFF.

## Why it was slow

**1. The hosted Linux sanitizer caches hit 0-16 % in the median.** Their 1300M cap had cleared the object sets
in September (945-1084 MiB). In October the sets outgrew it, and a least-recently-used cache
smaller than its object set serves nothing, because each miss evicts the entry needed next. On
2026-10-04 UBSan and TSan hit 100 % and built in 4-5 minutes; on 2026-12-22 a pull request that
changed no compiled file (#2148) hit 162 of 2287 and built for 96 minutes. Reproduced with sccache
0.15.0 and 40 toy files: at a cap of 85 % of their objects, 0 hits on every rebuild of unchanged
sources, and 33 of 40 at once when the same directory got a larger cap.

**2. The self-hosted compiler cache hit about 2 %.** #1314 turned the precompiled header on there on
2026-09-18. ccache reuses a Clang PCH only while every header in it keeps its timestamp, a CI run
unpacks its dependencies fresh, and every file that uses the PCH hashes its bytes. The branch that
first had the change went from 4-7 minutes a build to 45-47, and no build on the machines ran warm
again. GCC is not affected: the AMD nightly hits 30-54 % with its PCH, which is what a day of
source changes explains.

**3. A pull request recompiles what master already built.** Over 56 Windows pull request builds,
40 % of the missed objects were identical to ones a master run built, only not yet in the snapshot
the pull request restored: the master run that saves it took three to five hours itself. Another
53 % were the pull request's own changes (800-1000 files behind widely included headers), and 7 %
had been built by another pull request. Keeping a pull request's own objects between its pushes
would have saved only 16 %.

**4. Work without a cache.** The KESTREL configuration (107 files) was compiled after the Windows
snapshot was saved, so on every run. Steam and Vulkan OFF have no compiler cache on hosted runners.

The deletion of a live Windows cache during an image roll (#2063) did not happen in these five days.
It cost 214-277 minutes per build when it did, on 2026-12-16.

## What the first pull request changes

| Change | Expected effect |
|---|---|
| Sanitizer builds run sccache at 8G and save a snapshot pruned to what the build used | hits from about 10 % to about 47 % with a nightly snapshot (from the object manifests of 59 real runs) |
| No PCH on the self-hosted machines | builds with few changed files in minutes again, on both machines |
| Hosted sanitizer builds use 4 jobs (Windows 3) instead of 2 | shorter compile phases; the heavy files are held to one at a time |
| Steam and Vulkan OFF run on the machines for every pull request and push of ours | about 8 % of the hosted minutes leave the full pool |
| KESTREL tests under UBSan run in parallel, longest first | 109 minutes become about 35 (replayed with the measured case times) |
| KESTREL objects of the Windows build are cached | about 20 minutes less on every Windows run |
| Superseded vcpkg archives are dropped | 4.4 GiB of the store and of every download |
| A Windows cache that is still read survives an image roll (#2063) | no cold builds on the older image during a roll, as long as both entries fit under the 20000 MiB ceiling; otherwise the older one is still deleted, with a warning |
| A pull request that touches only tools or docs starts no engine build. Exceptions: two guides and the notices beside the models that an engine test reads, and the build lock (the owner's list below) | 6 of the last 144 pull requests; after a merge also Steam and Vulkan OFF, which built for every one |

No check was dropped. Every engine and KESTREL test that ran before runs in the same job, except that
the KESTREL UBSan cases now run in several processes, with a proof that each listed case was reported.
The unit tests of our own scripts run on every pull request in `pre-commit.yml`, and the two suites
that need Windows in `build-tooling-tests.yml` when their scripts change.

## Next pieces

First, a gap instead of a saving:

**A GCC syntax check on pull requests.** Only the GPU nightlies compile with GCC, so #2200 merged with
every pull request check green and broke the GCC build: an incomplete type in `Components.h`
(`Ref.h:309: cannot convert 'SoundGraphSound*' to 'RefCounted*'`, GCC 14.3.1, run 51373203958).

- What to compile: the changed `.cpp` files and three includers of each changed header, with
  `-fsyntax-only`. The error was in each of the first six files compiled, so one includer would have
  shown it. Compiling every includer is not cheap: `Components.h` has 735, and 21 of the last 60 merges
  would have meant more than 500 files. With three per header the median merge (2 headers, 5 or 6
  `.cpp` files) needs about 12.
- Where: the self-hosted machines, which have the nightly's GCC, for our own pull requests only. The
  configure and generated headers can follow `clang-tidy.yml`, which already prepares a tree without
  building the engine. The includers can come from `scripts/build_graph_report.py`'s include scan.
- Proof before it lands: it must fail on 4c1436b49 and pass on the commit that fixes it. That also
  answers whether GCC reports this kind of error under `-fsyntax-only`, which is not verified yet.
- What it does not catch: an error only one particular includer triggers, and link errors. The
  nightly stays the full GCC build.

Then the savings, by measured size:

1. **Split the Windows compile over several jobs.** A change to a widely included header still means
   1000-1400 files at about 180 minutes on four cores. Helper jobs that each compile a part and hand
   over their cache entries are the only way found so far to bring that under 90 minutes. It needs
   free hosted slots first, so it comes after the numbers above are confirmed.
2. **Build once for lavapipe.** On a pull request both shards of Vulkan Software Conformance compile
   the same tree for about 150 minutes; the second one can take the first one's test program. The Cross-Vendor nightly
   (190-300 minutes of building, no cache) can take the Windows nightly's.
3. **Refresh the Linux sanitizer caches on master pushes.** Expected hits 56 % instead of 47 %, for
   about 600 hosted minutes a day. Worth it only if the pool has room.
4. **ASan + LSan on the machines also for `ci-full-checks` pull requests.** About 215 hosted minutes
   a run. Depends on how much time the machines have left once their builds are warm.
5. **Fuzzing on pull requests** builds its harnesses for 33 minutes without a compiler cache.

## Decisions for the owner

Moving a check from pull requests to the nightly needs a decision. The minutes are hosted job time
per complete run, before any of the changes above.

| Check | Minutes per pull request run | What a nightly-only run would mean |
|---|---:|---|
| TSan (build and 4 shards) | 244 | data races found the next morning instead of before the merge |
| UBSan (build and 4 shards) | 224 | the same for undefined behaviour, and the KESTREL UBSan run |
| ASan on Windows (build and 4 shards) | 188 | memory errors are still caught by ASan on Linux; Windows-only code is not |
| ClusterFuzzLite PR | 94 | the nightly fuzzing covers the same harnesses for longer |
| SonarCloud after every master push | 218 | one scan a night instead of about six a day; new findings appear up to a day later |
| Build memory census, for a change to `build-lock.ps1` | three full engine builds | the script is a tool, so today a tools-only pull request can still compile the engine (3 of the last 144 changed it). Its unit tests now run without that; the weekly census still builds through it |

Recommendation: take the last row now, it costs no coverage of the engine. For the others, decide after
the first pull request's effect is measured. If the pool is still full, take SonarCloud and
ClusterFuzzLite first: SonarCloud does not run on pull requests at all, and ClusterFuzzLite failed none
in the five days.
