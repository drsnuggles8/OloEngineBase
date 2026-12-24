# A warm compiler cache can still rebuild everything

Print `ccache -s -v` (or the sccache equivalent) after every CI build, and read the
**uncacheable** and **miss-reason** lines, not the hit rate. A cache directory that is
present, warm and growing proves nothing about whether the compiles in front of it are
cacheable at all. Two defects in this repo made every engine object a miss on every run
while every cache counter looked healthy, and a third did the same on one machine.

## 1. The precompiled header made the compile uncacheable

ccache does not cache a compile that uses a PCH unless `CCACHE_SLOPPINESS` contains
`pch_defines,time_macros`, and GCC additionally needs `-fpch-preprocess` on the compile
(ccache manual, *Precompiled headers*; clang needs nothing beyond what CMake emits). Every
engine target here uses a PCH, so on the AMD job (ccache 4.x on Rocky 9; record the version
with the numbers, the output format and the flags below both depend on it) the statistics
read:

```
Cacheable calls:                      51 / 1468 ( 3.47%)
Uncacheable calls:                  1417 / 1468 (96.53%)
  Could not use precompiled header: 1417 / 1417 (100.0%)
```

**"Cacheable" is not "hit".** It is the count of invocations ccache was willing to consider
at all; hits and misses are a separate breakdown *within* it. Here only 51 of 1468 compiles
were even eligible, and the other 1417 went straight to the compiler. Those 51 were the
vendor and test objects, which have no PCH. That is also why #1009 measured a ~46 % per-run
hit rate on the olo-ci runners and called it a working cache: the rate was over the eligible
subset, not over the build.

Fix: `CCACHE_SLOPPINESS` in both self-hosted setups, `-fpch-preprocess` for GCC in
`olo_enable_pch`.

**On a Clang CI runner, turn the PCH off instead: `-DOLO_ENABLE_PCH=OFF`** (#2213). The compile
counts as cacheable then, and still hits on nothing. Clang stores each header's timestamp in the
PCH, so ccache reuses a PCH only while every header in it keeps its timestamp, and every file that
uses the PCH hashes its bytes. A CI run unpacks vcpkg's headers fresh, so each run makes a new PCH.
Measured on a toy project with clang 19 and ccache 4.11.3, the box's version: headers rewritten
with the same content, 0 of 5 hits with the PCH and 4 of 4 without. On the box, builds took 4-7
minutes before #1314 turned the PCH on and 45-47 after, from 2026-09-18 to 2026-12-23. A cold build
took the same time either way, and without the PCH the two runner slots share their objects.
`setup-linux-build` passes the option to every self-hosted job that uses it. GCC keeps its PCH:
the AMD nightly's producers run in ccache's dependency mode and its build hits as expected.

## 2. A per-commit macro on every translation unit

`OLO_BUILD_GIT_HASH` and `OLO_BUILD_TIMESTAMP` were target-wide compile definitions on
the engine. The hash changes with every commit and the timestamp with every configure,
and every compiler cache hashes the command line, so every engine object missed on every
CI run and on every local reconfigure. Only `BuildInfo.cpp` reads them; it now gets the hash
from a generated header and the timestamp from a per-source definition. Anything that embeds a hash, a date or a counter must
be scoped to the one file that consumes it.

**A path that names the worktree is the same defect, seen from another worktree.** Seven such
definitions on `OloEngine-Tests` cost every test object its direct hit from other worktrees, and the
139 files that expanded one were compiled again in each
([measurements](../analysis/build-layers-and-rebuilds-1574.md#what-this-branch-changed), #1574).
`base_dir` rewrites include paths, never the value of a `-D`. Put the definition on one source file
that hands the path out through a function, as `OloEngine/tests/TestPaths.cpp` does;
`olo_refuse_worktree_paths_in_definitions()` in `cmake/CompilerCache.cmake` stops the configure when
a target of the engine, the editor core or the tests has one.

## 3. A compiler option the cache does not know

ccache refuses a compile whose command line has an option it cannot parse, and a new ccache may
refuse one that an older version let through. CMake spells C++23 for clang-cl as
`-clang:-std=c++23`. With ccache 4.14.4 that made 27,359 of 27,647 calls on one machine
`unsupported_compiler_option`, and the cache held 296 files after a day of full builds. Nothing in
a build log shows it. `cmake/CompilerCache.cmake` now uses clang-cl's own `-std:c++23preview`, which
the frontend receives as the same `-std=c++23`, and warns at configure time when the cache refuses a
probe compiled with that flag. To find the option for another case, run one compile with
`CCACHE_LOGFILE` set and search the log for `is unsupported`.

## 4. The counters are shared, so per-build statistics need a stats log

`CCACHE_DIR` on this box is deliberately shared by every job (one Unix account, one LRU).
The counters inside it are shared too. `ccache -z` before a build therefore zeroes a
*concurrent* job's counters, and `ccache -s` after it reports that job's compiles as yours.
The first two runs with a statistics step reported 2843 and 1619 "cacheable calls" for a
build with 1482 ninja edges, which is how this was noticed: a count above the edge count,
and two different counts for the same build.

Set `CCACHE_STATSLOG` to a per-run path and report it with `ccache --show-log-stats -v`
(ccache 4.3+). That summarises only the invocations this job made. Never `ccache -z` in a
shared directory. `.github/actions/setup-linux-build` sets the path on our own Linux machines, for
every job that uses it. `gpu-conformance-amd.yml` does not use it and sets its own.

## How to tell

- The build step takes compile time on a change that touched no C++ (24 of the AMD
  job's 31 minutes for a shader edit).
- The cache is small relative to its limit after weeks of runs.
- The hit rate is steady at a fraction that matches "everything without a PCH".
- Hits per build stay at one small constant (60 of 2300 on the box, whatever the change was): those
  are the files without a PCH.
- A "cacheable calls" count that exceeds the build's compile count, or differs between two runs of the same build: the counters are being shared with another job.

Related: [ci-cache-that-looks-alive.md](ci-cache-that-looks-alive.md) for the Actions
cache side of the same lesson.
