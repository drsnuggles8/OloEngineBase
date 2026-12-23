# Freezing builds while a GPU timing run measures

A build beside a timing run spoils its frame times, and a build can take 40 minutes. So
`build-lock.ps1` freezes its own running build while another worktree's timing run measures, and
resumes it afterwards (#2158). Nothing is killed or restarted.

## Rules

- **Never kill or restart a build that logs `[build-lock] paused`.** It goes on by itself, and its
  output and exit code are those of an unpaused build ([the trial](#the-trial)).
- **Freeze only through `build-lock.ps1`.** It freezes the members of its own job object. Never
  suspend a process by its name, and never suspend another worktree's.
- **A new build-time step with its own time limit goes on the list in `build-pause.ps1`**
  (`TimedStep`). A step frozen past its limit fails the build when it resumes. Known ones: CTest's test
  discovery (`DISCOVERY_TIMEOUT`), a CMake regenerate (it can download), vcpkg, git and curl transfers.
  The lock lets such a step finish first, usually in seconds.
- **A wait inside the build counts running time, not wall time.** Wait in short slices and drop a slice
  that came back long after its time, as `link-semaphore.ps1` does: a timed wait the process was frozen
  in is over the moment it resumes, and every frozen link would then start at once.
- **Whatever takes a timing claim away ends in `settle_quiet()`** (`fleet_gpu.py`), and whatever starts or
  restarts a claim's minutes asks whether they still fit the window. The builds obey what is saved in the
  ledger, and nobody may come by to correct it.
- **A server that other programs use too goes on `SharedServers`** in the same file (`mspdbsrv`,
  `VBCSCompiler`, git's fsmonitor daemon, console hosts). Freezing one hangs its other clients.
- **Put only a plain build in `-Command`.** A configure, a script, a test run or WSL under the lock is
  not frozen, so a timing run has to wait for it.

## Who does what

| part | does |
|---|---|
| `fleet.py gpu start` | writes `gpu.quiet` into the fleet ledger, waits until every build stands still, starts the claim's minutes |
| `build-lock.ps1` | reads the ledger every 5 s, freezes or resumes its build, publishes `olo-build-state/<pid>.json` beside the lock files |
| `build-pause.ps1` | the freeze itself |
| `lock-status.ps1` | joins the published state to the lock's slots for `gpu status` |

## Why a build cannot stay frozen

| what ends | what resumes the build |
|---|---|
| the run releases its claim | the next look at the ledger, within 5 s |
| the run overruns, or `fleet.py`, the watcher or the session crashes | `gpu.quiet` carries its own end time, which the lock checks by itself |
| the claim's `--pid` process | the lock checks that process on every look |
| the next timing run withdraws, or turns out to wait for a build | the same command, or the watcher's next pass. With another run due behind it, the builds stay frozen for that one, but no longer than 10 min after the last run's claim was released or its time ran out |
| a timing run without `--pid` crashes with its session | the watcher releases the claim after 5 min; without a watcher, its end time |
| `gpu start` is killed while it waits | its request is a 2-minute lease |
| the lock script is killed, or the user signs out | Windows: the suspension belongs to a handle of that script (`NtCreateProcessStateChange`) and ends with it |
| the lock script hangs | a 2-minute lease on a timer thread. It also deletes the published record, or `gpu start` would count the build as frozen. A program that has the file open can delay that: the thread tries again every second until the record is gone |
| the ledger is unreadable | the third failed look |

## What is not frozen, and what then happens

| build | the timing run |
|---|---|
| not a plain build, or `-IgnoreGpuClaim` | waits for it |
| less than `-PauseMinFreeGB` (12) GB free: a frozen build keeps its memory | waits for it |
| its worktree's `build-lock.ps1` is older than #2158 | waits for it. Such a lock still holds its new builds off from the grant on |
| the claim's own worktree's running build | waits for it. A waiting one is held off like any other |
| a build started outside the lock | is not seen, as before |

A due claim that has to wait stays queued for up to 15 min, so correctness claims and builds use the
box. Then it takes the box, and no further build of another worktree that could not be frozen starts (`-IgnoreGpuClaim` aside),
however long the running ones take. It gives the box back when its minutes no longer fit the window. With no watcher running, the
lock stops waiting for it after an hour.

## The trial

2026-12-22, Windows 11 build 26300: a small CMake and Ninja project built through `build-lock.ps1`, one
step kind per build. Each build was frozen once in the middle of its step, then its directory was
built again without a pause, at the same path, and every output file compared byte by byte. A control
pair of two unpaused builds was identical for every kind too, so a difference would have shown.

| frozen during | processes frozen | 1 min | 10 min | 30 min |
|---|---|---|---|---|
| compile (2 `clang-cl`) | 5 | identical | identical | identical |
| compile through ccache, on a miss | 7 | identical, then 6 of 6 hits | the same | the same |
| link (`lld-link` with LTO, behind the link semaphore) | 7 | identical, PDB too | identical | identical |
| shader (`FidelityFX_SC`, 50 files) | 7 | identical | identical | identical |
| C# (`dotnet build`) | 5 | identical | identical | identical |

Every build exited 0. The frozen processes used at most 0.02 s of CPU in 30 minutes and kept their
memory (0.1 to 1.1 GB here). The one failure was the one to expect: a build frozen for 20 s inside a
test discovery with a 10 s limit failed on resume with `Process terminated due to timeout`, which is
why the lock never freezes that step.

In a throwaway repository with two of these builds running, a timing claim had a quiet box after 10 s;
a second one took over without the builds using any CPU in between; and 3 s after that run was killed,
with no `fleet.py` running, both builds went on and exited 0. Repeated on 2026-12-23 with
the merged code (master 7a0e2cb45): 9.8 s, no CPU in between, and 0.7 s.

2026-12-23, an engine build: `OloServer` Debug on the same commit. `SceneSerializer.cpp` and
`ScriptGlue.cpp` were compiled anew and the server linked, once frozen for 1 min while compiling and for
1 min while linking, and twice without a pause.

| frozen during | processes frozen | CPU while frozen | memory kept |
|---|---|---|---|
| compile (2 `clang-cl` behind ccache) | 7 | 0.000 s | 0.3 GB |
| link (`lld-link`) | 8 | 0.000 s | 2.2 GB |

All three builds exited 0. Both object files (70 MB each) and `OloServer.exe` (207 MB) were identical in
all three, apart from the time stamps the compiler and the linker write. `OloServer.pdb` was not compared.
Not tried on an engine build: a pause of 10 min or more, and the link of `OloEngine-Tests`.

Both tables count the frozen processes without `conhost.exe`, which the lock never freezes.
