<#
.SYNOPSIS
  Cross-worktree build gate. Admits a bounded number of builds across every OloEngine worktree.

.DESCRIPTION
  One clean Debug build peaks at ~47 GiB on this 64 GB host (issue #759) — and CLAUDE.md's
  "never build the msvc and clangcl trees at the same time" rule was previously enforced only
  by each agent checking for live MSBuild/ninja processes at whatever moment it happened to
  look. Two sessions checking simultaneously both see "clear".

  CONCURRENCY IS EARNED, NOT DEFAULT. This began as a hard 1-at-a-time mutex, and that is
  still what an ordinary `build/` tree gets. Measured 2026-08-20 across three worktrees, pure
  serialisation cost 43 minutes of waiting against 58 minutes of building — including one
  build that waited 13.8 minutes to run for 1.1. So a SECOND slot is now granted, but only to
  a build that is genuinely throttleable, and only when every current holder is too:

    * it must target the cached Ninja tree, which carries the cross-tree link semaphore
      (cmake/LinkSemaphore.cmake) and the compiler cache. The Visual Studio generator ignores
      CMAKE_<LANG>_LINKER_LAUNCHER, Ninja job pools and CMAKE_<LANG>_COMPILER_LAUNCHER alike,
      so a `build/` tree has no link bound at all — two of those is exactly the shape that was
      measured leaving this host 4.7 GiB free;
    * free memory must be at least -ConcurrentMinFreeGB;
    * and the per-build lane ceiling is divided among the active builds, so two concurrent
      builds get 6 lanes each rather than 12 — the number originally chosen for a world where
      builds could overlap.

  Every uncertainty answers NO. The cost of a wrong no is a queue wait; the cost of a wrong
  yes is an OOM that loses every session's work. -MaxConcurrent 1 restores the original
  behaviour exactly.

  This makes the rule mechanical. The lock lives in the shared git-common-dir, which every
  worktree resolves to the same path by construction, so it serialises across worktrees without
  any coordination between the sessions.

  OWNERSHIP IS THE OS FILE HANDLE, not the file's existence. The holder keeps an exclusive
  write handle open for the whole build (FileShare.Read, so waiters can still read the metadata
  to report who is building). Acquisition is therefore a single atomic operation: either the
  open succeeds and you own the lock, or it fails and you queue.

  This replaces an earlier read-then-judge-then-delete scheme, which had two races:
    * a waiter could read the lock file during the holder's write window, see empty/partial
      JSON, judge it "stale" and delete a live lock — putting two builds side by side;
    * the check and the Remove-Item were separate steps, so "is it stale?" and "take it" were
      not atomic.
  With a held handle neither exists: nothing outside the owner can release it. A crashed or
  killed holder releases automatically, because Windows closes handles on process exit — so
  there is no dead-PID special case to get wrong. A *hung but alive* holder keeps the lock
  until -TimeoutMinutes expires, which is deliberate: silently stealing from a live build is
  the failure this script exists to prevent, so the waiter reports and stops instead.

  PARENT WATCH. That last guarantee has a hole: a build whose *launching session* dies keeps
  running, keeps the lock, and keeps eating ~47 GiB, with nobody left who will ever stop it.
  That happened here — a build outlived the editor window that started it and held the lock
  ~45 minutes past the point its work was merged. So the build runs as a child process while
  this script polls the process that launched us; if that process is gone for -ParentGracePolls
  consecutive polls, the whole build tree is killed and the lock released. The launcher is
  pinned by (pid, StartTime), not pid alone, because Windows recycles pids and a recycled
  parent would read as alive forever. Every ambiguous reading (no parent recorded, StartTime
  unreadable) fails OPEN — a spurious kill of a live build is worse than a missed orphan.
  A stronger version of this would put the child in a Windows Job Object with
  KILL_ON_JOB_CLOSE, which would also cover *this* script being killed; that needs P/Invoke
  and has not been worth it yet.

  Bypassing the lock is no longer merely discouraged: a PreToolUse hook in .claude/settings.json
  (.claude/hooks/claude-build-lock-guard.py) denies any agent tool call that starts a build without
  going through this script. A human typing `cmake --build` in their own terminal still
  bypasses it, which is fine — the problem being solved is unattended agent sessions colliding.

.PARAMETER Command
  The build command to run under the lock. Its exit code is what this script returns.

.PARAMETER TimeoutMinutes
  How long to wait for the lock before giving up. Default 180 (longer than the slowest observed
  local full build, so a legitimate queue never fails).

.PARAMETER NoParentWatch
  Disable the orphan cleanup described above and let the build outlive its launcher. For a build
  deliberately detached from the session that started it.

.PARAMETER ParentGracePolls
  Consecutive polls the launching process must be absent before the build is killed. Default 2,
  so ~10s at the default -ParentPollSeconds — long enough that a momentary read failure does not
  kill a healthy build.

.PARAMETER Jobs
  Build parallelism, decided at ACQUIRE time rather than by the caller.
    0  (default) derive it from measured free memory — see Get-AdaptiveJobs. The value
       REPLACES whatever --parallel N / -jN the command carries, in either direction: it
       lowers a caller's -j6 when memory is tight just as readily as it raises it.
    >0 pin exactly this many jobs.
    -1 do not touch the command at all; run it verbatim.

.PARAMETER Priority
  Sort this ticket ahead of every non-priority waiter. It only changes WHOSE TURN IS NEXT —
  it never preempts a running build, because killing one throws away all its work. FIFO still
  holds within the priority band. One-shot: it applies to this invocation only, and by policy
  the user asks for it.

.PARAMETER MaxConcurrent
  Ceiling on builds running at once, machine-wide. Default 2. A slot past the first is only
  granted under the conditions above, so this is an upper bound rather than a target — most
  builds still run alone. Pass 1 to restore the original hard mutex.

.PARAMETER ConcurrentMinFreeGB
  Refuse a second concurrent build below this much free memory. Default 24, which leaves room
  for the measured two-linker working set (avg 43.4 GiB, max 55.3 of 64).

.PARAMETER LockDir
  Where the slot files, queue tickets, admission lock and metrics live. Default: the shared
  git-common-dir. Tests pass a temporary directory so they never touch the live lock.

.PARAMETER LedgerPath
  The fleet ledger (.claude/scripts/fleet.py) read for a timing GPU claim. Default:
  <LockDir or git-common-dir>/olo-fleet/ledger.json.

.PARAMETER IgnoreGpuClaim
  Build even while another worktree's timing GPU claim holds the box (see the GPU timing gate
  in the script body). Only on the owner's word: a build beside a timing capture spoils it.

.PARAMETER GpuGateGraceMinutes
  A timing claim this far past its max no longer holds builds off. Default 30.

.PARAMETER PauseMinFreeGB
  Do not freeze this build for a timing run below this much free memory: a frozen build keeps its
  memory, and the run needs some. The run then waits for the build instead. Default 12.

.EXAMPLE
  pwsh -File build-lock.ps1 -Command 'cmake --build build --target OloEngine-Tests --config Debug --parallel 6'

.EXAMPLE
  # The cached tree: ~3.5x faster warm, and the only kind eligible for a concurrent slot.
  pwsh -File build-lock.ps1 -Command 'cmake --build build-cached --target OloEngine-Tests --config Debug --parallel 6'
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string] $Command,
    [int] $TimeoutMinutes = 180,
    [int] $PollSeconds    = 15,
    [switch] $NoParentWatch,
    [int] $ParentPollSeconds = 5,
    [int] $ParentGracePolls  = 2,
    # 0 = derive from free memory at acquire time (see Get-AdaptiveJobs). A positive
    # value pins it. -1 disables the rewrite entirely and runs $Command verbatim.
    [int] $Jobs = 0,
    # Jump ahead of non-priority tickets. NEVER preempts a running build. One-shot:
    # it applies to this invocation only. Policy: the user asks for it.
    [switch] $Priority,
    # How many builds may run at once, machine-wide. 1 restores the original hard mutex.
    # A slot beyond the first is only ever granted under the conditions in
    # Test-ConcurrencyAdmissible — it is a ceiling, not a promise.
    [int] $MaxConcurrent = 2,
    # A second concurrent build is refused below this much free memory. 24 GiB leaves
    # room for the measured 2-linker working set (avg 43.4 GiB, max 55.3 of 64).
    [int] $ConcurrentMinFreeGB = 24,
    # Where the slot files, queue, admission lock and metrics live. Default: the shared
    # git-common-dir. The tests pass a temporary directory so they never touch the live lock.
    [string] $LockDir = '',
    # The fleet ledger read for a timing GPU claim (see "GPU timing gate" below). Default:
    # <LockDir or git-common-dir>/olo-fleet/ledger.json.
    [string] $LedgerPath = '',
    # Build even while another worktree's timing claim holds the GPU box. Only on the owner's word.
    [switch] $IgnoreGpuClaim,
    # A timing claim this many minutes past its max no longer holds builds off: it is stale, and
    # the orchestrator's gpu-overdue row is the place to resolve it.
    [int] $GpuGateGraceMinutes = 30,
    # A frozen build keeps its memory: below this the timing run waits for the build instead.
    [double] $PauseMinFreeGB = 12
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# --- locate the shared lock -------------------------------------------------
# git-common-dir is the ONE directory every worktree of this repo shares.
$commonDir = (git rev-parse --path-format=absolute --git-common-dir 2>$null)
if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($commonDir)) {
    throw "not inside a git repository — cannot locate the shared lock directory"
}
$commonDir = $commonDir.Trim()
# $lockRoot holds every lock artefact; $commonDir stays the repository's (the ledger default).
$lockRoot = if ($LockDir) { (New-Item -ItemType Directory -Force -Path $LockDir).FullName } else { $commonDir }
if (-not $LedgerPath) { $LedgerPath = Join-Path (Join-Path $lockRoot 'olo-fleet') 'ledger.json' }
$lockPath = Join-Path $lockRoot 'olo-build.lock'
$me       = $PID
$here     = (Get-Location).Path

# --- slots ------------------------------------------------------------------
# Slot 0 keeps the original name so anything that reads the lock file (tooling, a human
# with `cat`) still finds the same path it always did. Extra slots are siblings.
#
# Each slot is an independent exclusive handle, so the SAFETY argument is unchanged from
# the single-lock design: ownership is the OS handle, a crashed holder releases
# automatically, and nothing outside the owner can release it. What changed is only HOW
# MANY handles exist — and a slot past the first is handed out under strict conditions
# (Test-ConcurrencyAdmissible), because two builds is a memory decision, not a fairness one.
if ($MaxConcurrent -lt 1) { $MaxConcurrent = 1 }
$slotPaths = @($lockPath)
if ($MaxConcurrent -gt 1) {
    foreach ($i in 1..($MaxConcurrent - 1)) {
        $slotPaths += (Join-Path $lockRoot "olo-build.slot$i.lock")
    }
}

# Admission must inspect slots created by OTHER callers, even with a smaller
# local ceiling. Reserve both historical slots for an exclusive request so an
# older two-slot wrapper cannot join it before all worktrees update.
function Get-KnownSlotPaths {
    @($slotPaths + (Join-Path $lockRoot 'olo-build.slot1.lock') +
      @(Get-ChildItem -LiteralPath $lockRoot -Filter 'olo-build.slot*.lock' |
        Where-Object { $_.Name -match '^olo-build\.slot[0-9]+\.lock$' } |
        ForEach-Object { $_.FullName })) | Select-Object -Unique
}
$admissionPath = Join-Path $lockRoot 'olo-build.admission.lock'

# --- metrics ----------------------------------------------------------------
# One JSONL line per build attempt, in the same shared directory as the lock so
# every worktree appends to ONE file. This exists to answer questions we have
# been guessing at: how long builds actually take, how long we actually wait,
# how often the lock is contended at all, and how much memory is free when a
# build starts (the input any future concurrent-admission policy needs).
#
# Every failure here is swallowed. Instrumentation must never be able to fail a
# build or, worse, prevent a release — so nothing in this section throws, and
# the record is written on a best-effort basis only.
$metricsPath = Join-Path $lockRoot 'olo-build-metrics.jsonl'

function Write-BuildMetric([hashtable] $Record) {
    try {
        $Record['ts'] = (Get-Date).ToString('o')
        $line  = ($Record | ConvertTo-Json -Compress -Depth 4) + "`n"
        $bytes = [System.Text.Encoding]::UTF8.GetBytes($line)
        # FileShare.Read excludes other WRITERS, so concurrent appenders serialise
        # by retrying rather than interleaving a half-written line.
        for ($attempt = 0; $attempt -lt 5; $attempt++) {
            try {
                $fs = [System.IO.File]::Open($metricsPath, [System.IO.FileMode]::Append,
                                             [System.IO.FileAccess]::Write,
                                             [System.IO.FileShare]::Read)
                try { $fs.Write($bytes, 0, $bytes.Length); $fs.Flush() } finally { $fs.Dispose() }
                return
            } catch { Start-Sleep -Milliseconds 50 }
        }
    } catch { }
}

# --- adaptive parallelism ---------------------------------------------------
# -j6 was chosen when NOTHING serialised builds and two could overlap. The mutex now
# guarantees exclusivity, so the cap and the lock defend the SAME hazard and we pay
# for it twice. Issue #759 measured -j12 at 1.3-1.6x the speed of -j6 for only ~2 GiB
# more peak, because a handful of heavy TUs set the peak, not the lane count.
#
# Still derived from MEASURED free memory rather than a constant: this box also hosts
# gh-runners for another repository, so "the mutex is held" does not mean "the machine
# is idle". Deliberately conservative — it has been OOM-killed once, and the cost of
# guessing high is losing every session's work, while guessing low is a slower build.
function Get-AdaptiveJobs([int] $ActiveBuilds = 1) {
    $free = Get-FreeMemoryGB
    if ($null -eq $free) { return 6 }        # unknown -> the old safe default
    $cpu = [Environment]::ProcessorCount
    # ~2.5 GiB per lane is well above the measured steady state and leaves room for
    # the heavy-TU spikes that actually set the peak.
    $byMemory = [int][math]::Floor(($free - 8) / 2.5)   # keep 8 GiB for everything else
    # The 12-lane ceiling was measured for a build that owns the machine. Split it
    # across concurrent builds, which lands two of them on 6 each -- the number chosen
    # back when builds COULD overlap, and for exactly that reason. Free memory already
    # reflects a build in progress, but only what it has allocated SO FAR, so it cannot
    # anticipate the other build's peak; dividing the ceiling is what covers that.
    #
    # A build already running is NOT re-capped when a second one joins — it keeps the lanes
    # it was granted, so the pair can briefly total more than 12. That is deliberate and it
    # is safe for the reason issue #759 measured: lane count barely moves peak memory (-j12
    # cost only ~2 GiB more than -j6, because a handful of heavy TUs set the peak). What
    # actually drives the peak is LINKING, and that is bounded machine-wide by the
    # semaphore in cmake/LinkSemaphore.cmake, not by this number.
    if ($ActiveBuilds -lt 1) { $ActiveBuilds = 1 }
    $ceiling = [int][math]::Floor(12 / $ActiveBuilds)
    $jobs = [math]::Min([math]::Min($byMemory, $ceiling), $cpu)
    if ($jobs -lt 2) { return 2 }
    return $jobs
}

# Rewrites an explicit --parallel N / -jN so the adaptive value actually takes effect;
# CMAKE_BUILD_PARALLEL_LEVEL alone cannot, because an explicit flag outranks it.
# Returns the command unchanged when it carries no such flag (the env var then applies).
function Set-CommandJobs([string] $Cmd, [int] $N) {
    # ${1} not $1: a bare $1 followed by the digits of $N reads as ONE group number
    # ("$2" + "10" -> $210 -> group 21), so the braces are load-bearing.
    $out = [regex]::Replace($Cmd, '(--parallel)(\s+)(\d+)', "`${1}`${2}$N")
    $out = [regex]::Replace($out, '(?<![\w-])(-j)\s*(\d+)', "`${1}$N")
    return $out
}

# --- who may build concurrently --------------------------------------------
# Concurrency is something a build tree EARNS by being throttleable, and the Visual
# Studio generator is not: it ignores CMAKE_<LANG>_LINKER_LAUNCHER (so the cross-tree
# link semaphore never runs) AND Ninja job pools (so OLO_LINK_JOBS does nothing) AND
# CMAKE_<LANG>_COMPILER_LAUNCHER (so there is no compiler cache either). Two concurrent
# `build/` trees is precisely the measured 3-linker shape that left this host with
# 4.7 GiB free. A cached Ninja tree carries both throttles, so two of those fit.
function Test-CachedTreeCommand([string] $Cmd) {
    if ([string]::IsNullOrWhiteSpace($Cmd)) { return $false }
    return ($Cmd -match '(?i)build-cached') -or ($Cmd -match '(?i)--preset\s+\S*dev-cached')
}

# Concurrency is admissible only when EVERY currently-held slot is throttleable, and so
# are we. A cached tree starting alongside a Visual Studio tree is still the unsafe pair,
# and the arriving build is the only party in a position to notice.
#
# DERIVED FROM HELD STATE, NEVER FROM THE SLOT INDEX. An earlier cut short-circuited
# "slot 0 is always fine", which is wrong: slot 0 being free does not mean nothing is
# building. Let A hold slot 0 and B hold slot 1; when A finishes, slot 0 is free while B
# is still linking, and an uncached C would have taken it unconditionally — landing
# exactly the pair this function exists to prevent. Slots are just handles; only the
# handles say who is running.
#
# Conservative on every uncertainty: a held slot whose holder record we cannot read, an
# unknown free-memory reading, or our own command not being a cached tree all mean "no".
# The cost of a wrong NO is a queue wait; the cost of a wrong YES is an OOM that loses
# every session's work.
function Test-ConcurrencyAdmissible([ref] $Reason) {
    # Held-ness is the handle, not the file: every slot file outlives its holder.
    $held = @()
    foreach ($p in (Get-KnownSlotPaths)) {
        if (-not (Test-Path $p)) { continue }
        if (Test-SlotFree $p)    { continue }
        $held += $p
    }
    # Nothing is building, so this is a lone build and no throttling argument applies —
    # an uncached tree is perfectly fine on its own, which is the common case.
    if ($held.Count -eq 0) { return $true }
    if ($held.Count -ge $MaxConcurrent) {
        $Reason.Value = "the requested $MaxConcurrent-build ceiling is already occupied"
        return $false
    }

    if (-not (Test-CachedTreeCommand $Command)) {
        $Reason.Value = 'this build does not target the cached (Ninja) tree'
        return $false
    }

    $free = Get-FreeMemoryGB
    if ($null -eq $free) {
        $Reason.Value = 'free memory could not be measured'
        return $false
    }
    if ($free -lt $ConcurrentMinFreeGB) {
        $Reason.Value = "only ${free} GB free (need ${ConcurrentMinFreeGB})"
        return $false
    }

    foreach ($p in $held) {
        $info = Read-HolderInfo $p
        # A slot that IS held but whose record we cannot read is the ambiguous case, and
        # ambiguity answers no: we cannot show that holder is throttleable, so we must
        # not assume it. (Previously this fell through to "continue", i.e. assumed safe.)
        if ($null -eq $info) {
            $Reason.Value = 'a slot is held but its holder record is unreadable'
            return $false
        }
        if ($info.PSObject.Properties['exclusive'] -and $info.exclusive) {
            $Reason.Value = 'an exclusive request is already running'
            return $false
        }
        $holderCmd = ''
        # StrictMode makes a missing property a hard error, and this JSON comes off disk.
        try { if ($null -ne $info.PSObject.Properties['command']) { $holderCmd = [string] $info.command } } catch { }
        if (-not (Test-CachedTreeCommand $holderCmd)) {
            $holderTree = ''
            try { if ($null -ne $info.PSObject.Properties['worktree']) { $holderTree = [string] $info.worktree } } catch { }
            $Reason.Value = "an uncached tree is already building$(if ($holderTree) { " in $holderTree" })"
            return $false
        }
    }
    return $true
}

function Get-FreeMemoryGB {
    try {
        # FreePhysicalMemory is in KB; 1MB (1048576) converts KB -> GB.
        return [math]::Round((Get-CimInstance Win32_OperatingSystem -ErrorAction Stop).FreePhysicalMemory / 1MB, 1)
    } catch { return $null }
}

# --- fair queue (tickets) ---------------------------------------------------
# The lock itself is still the exclusive file handle — that is what guarantees
# SAFETY and nothing here weakens it. The queue only decides WHOSE TURN it is to
# attempt the handle, which is a fairness layer on top.
#
# It exists because the previous poll-and-race starved arrivals badly: measured
# on 2026-08-19, two waiters that arrived at 11:33 were still waiting at 13:55
# while one that arrived at 11:39 acquired at 13:19 and built. With a 15s race
# and six contenders, arrival order carried no weight whatsoever.
#
# There is no daemon, so every waiter must independently reach the SAME verdict
# from shared state. The rule is therefore a pure, deterministic function of the
# ticket files: sort by (enqueued, pid), and only the head attempts the handle.
#
# Everything here FAILS OPEN. An unreadable queue, a vanished ticket, a directory
# we cannot create — all fall back to racing for the handle exactly as before.
# A fairness layer must never be able to deadlock the thing it is scheduling.
$queueDir        = Join-Path $lockRoot 'olo-build-queue'
$myTicket        = $null
$myEnqueuedTicks = 0
$exclusiveWaiterAhead = $false   # set by Get-QueueAhead
$exclusiveWaiterPid   = $null

function Get-MyStartTicks {
    try { return (Get-Process -Id $PID -ErrorAction Stop).StartTime.Ticks } catch { return $null }
}

# Both machine-read fields are stored as integer TICKS, never as date strings.
# ConvertFrom-Json silently coerces anything ISO-8601-shaped into a [DateTime],
# which broke this twice over: the liveness check compared a string against a
# DateTime (so every ticket, including our own, read as dead and got reaped), and
# the ordering key came back locale-formatted to whole seconds — unsortable and
# tie-prone. Integers survive the round trip untouched. `enqueuedText` is for
# humans reading the file and is never used for logic.
function Add-QueueTicket([long] $KeepTicks = 0) {
    # $KeepTicks re-enters the queue at the original arrival time: a waiter that stepped out
    # while a timing GPU claim held builds off (see the GPU timing gate) keeps its place.
    try {
        if (-not (Test-Path $queueDir)) { New-Item -ItemType Directory -Path $queueDir -Force | Out-Null }
        $now  = Get-Date
        $ticks = if ($KeepTicks -gt 0) { $KeepTicks } else { $now.Ticks }
        # Name sorts chronologically for humans; ordering is decided by the JSON.
        $path = Join-Path $queueDir ('{0}-{1}.json' -f $now.ToString('yyyyMMddHHmmssfff'), $me)
        $rec  = @{ pid           = $me
                   startTicks    = Get-MyStartTicks
                   enqueuedTicks = $ticks
                   enqueuedText  = (New-Object DateTime $ticks).ToString('o')
                   worktree      = $here
                   priority      = [bool] $Priority
                   exclusive     = [bool] $exclusiveBuild
                   command       = $Command } | ConvertTo-Json -Compress
        Set-Content -LiteralPath $path -Value $rec -Encoding UTF8
        $script:myEnqueuedTicks = $ticks
        return $path
    } catch { return $null }
}

function Remove-QueueTicket {
    if ($null -ne $script:myTicket) {
        try { Remove-Item -LiteralPath $script:myTicket -Force -ErrorAction SilentlyContinue } catch { }
        $script:myTicket = $null
    }
}

# Live tickets ahead of us, or $null when the queue cannot be trusted (caller
# then races, i.e. old behaviour). Reaps tickets whose owner is gone — pinned by
# (pid, StartTime) because Windows recycles pids and a recycled owner would keep
# a dead ticket at the head forever, blocking every real waiter.
function Get-QueueAhead {
    $files = $null
    try { $files = @(Get-ChildItem -LiteralPath $queueDir -Filter '*.json' -File -ErrorAction Stop) }
    catch { return $null }

    $live = @()
    foreach ($f in $files) {
        $rec = $null
        # An unreadable ticket is skipped but NOT reaped: it is most likely being
        # written right now, and deleting it would drop a legitimate waiter.
        try { $rec = Get-Content -LiteralPath $f.FullName -Raw -ErrorAction Stop | ConvertFrom-Json } catch { continue }
        if ($null -eq $rec) { continue }

        $alive = $true
        try {
            $p = Get-Process -Id ([int] $rec.pid) -ErrorAction Stop
            if ($null -ne $rec.startTicks) {
                # Unreadable StartTime is not proof of death — treat as alive.
                try { $alive = ($p.StartTime.Ticks -eq [long] $rec.startTicks) } catch { $alive = $true }
            }
        } catch { $alive = $false }

        if (-not $alive) {
            try { Remove-Item -LiteralPath $f.FullName -Force -ErrorAction SilentlyContinue } catch { }
            continue
        }
        $prio = $false
        try { if ($null -ne $rec.priority) { $prio = [bool] $rec.priority } } catch { }
        # A ticket written before this field existed reads as non-exclusive, which is what
        # every caller assumed until #1386.
        $excl = $false
        try { if ($null -ne $rec.exclusive) { $excl = [bool] $rec.exclusive } } catch { }
        $live += [pscustomobject]@{ EnqueuedTicks = [long] $rec.enqueuedTicks
                                    Pid           = [int] $rec.pid
                                    Worktree      = [string] $rec.worktree
                                    Exclusive     = $excl
                                    # Sort key: 0 sorts before 1, so priority first.
                                    PrioKey       = $(if ($prio) { 0 } else { 1 }) }
    }

    # Priority first, then arrival. FIFO still holds WITHIN each band, so an override
    # jumps the queue without turning the rest of it back into a lottery.
    $sorted = @($live | Sort-Object PrioKey, EnqueuedTicks, Pid)
    $script:exclusiveWaiterAhead = $false
    for ($i = 0; $i -lt $sorted.Count; $i++) {
        if ($sorted[$i].Pid -eq $me) { return $i }
        # The FIRST exclusive ticket ahead is the one admission is waiting on.
        if ($sorted[$i].Exclusive -and -not $script:exclusiveWaiterAhead) { $script:exclusiveWaiterAhead = $true; $script:exclusiveWaiterPid = $sorted[$i].Pid }
    }
    return $null   # our own ticket is gone — fail open rather than wait forever
}

# True when a NEWER live ticket exists for this same worktree running the SAME command:
# that session has re-queued an identical build, so ours is a stale snapshot of a tree
# that has already moved on. Building it wastes the slot and produces a binary nobody
# wants. The newest request wins; we stand down.
#
# The command must match too. Matching on worktree ALONE was the first cut and it is
# wrong: a session legitimately queues different targets back to back (OloEngine-Tests
# then OloEditor), and superseding on worktree alone silently cancelled the first one.
# Only an identical re-queue is genuinely redundant.
#
# Cooperative by construction — one process cannot make another exit, so the superseded
# waiter notices this itself on its next poll. Fails CLOSED (returns $false): if the
# queue cannot be read we keep waiting rather than abandoning a legitimate build.
function Test-Superseded {
    # Standing down means exit 0 — the caller believes the build SUCCEEDED. So every
    # ambiguity in here must resolve to "not superseded"; a wrongly-skipped build is
    # far worse than a redundant one.
    #
    # First: if we never got a ticket, Add-QueueTicket returned $null and left
    # $myEnqueuedTicks at 0. Every real ticket's enqueuedTicks exceeds 0, so the
    # "newer than us" test below would call ANY live sibling a successor and we would
    # silently exit 0 without building. With no timestamp of our own, never stand down.
    if ($script:myEnqueuedTicks -le 0) { return $false }

    try { $files = @(Get-ChildItem -LiteralPath $queueDir -Filter '*.json' -File -ErrorAction Stop) }
    catch { return $false }

    foreach ($f in $files) {
        $rec = $null
        try { $rec = Get-Content -LiteralPath $f.FullName -Raw -ErrorAction Stop | ConvertFrom-Json } catch { continue }
        if ($null -eq $rec -or [int] $rec.pid -eq $me) { continue }
        if ([string] $rec.worktree -ne $here) { continue }
        if ([string] $rec.command -ne $Command) { continue }
        if ([long] $rec.enqueuedTicks -le $myEnqueuedTicks) { continue }

        # Liveness pinned by (pid, startTicks), as in Get-QueueAhead. Pid alone is not
        # enough — Windows recycles them, so a dead successor whose pid was reused would
        # read as alive and we would stand down for a build that will never run. Note
        # this fails the OPPOSITE way to Get-QueueAhead's reaper: there, an unreadable
        # StartTime means "assume alive" so a healthy ticket is never reaped; here it
        # means "not a confirmed successor" so a real build is never skipped.
        $successorAlive = $false
        try {
            $p = Get-Process -Id ([int] $rec.pid) -ErrorAction Stop
            if ($null -eq $rec.startTicks) {
                $successorAlive = $true          # older ticket format: pid match is all we have
            } else {
                try { $successorAlive = ($p.StartTime.Ticks -eq [long] $rec.startTicks) } catch { $successorAlive = $false }
            }
        } catch { $successorAlive = $false }

        if ($successorAlive) { return $true }
    }
    return $false
}

# --- parent watch -----------------------------------------------------------
# Identity of the process that launched us, so an orphaned build can be cleaned
# up. Captured as (pid, StartTime): Windows recycles pids, and a recycled parent
# would read as alive forever. $null disables the watch — every reading we cannot
# trust fails OPEN, because killing a healthy build is worse than missing an
# orphaned one.
function Get-ParentIdentity {
    try {
        $self = Get-CimInstance Win32_Process -Filter "ProcessId=$PID" -ErrorAction Stop
        $parentPid = [int] $self.ParentProcessId
        if ($parentPid -le 0) { return $null }
        $parent = Get-Process -Id $parentPid -ErrorAction Stop
        return [pscustomobject]@{ ProcessId = $parentPid; StartTime = $parent.StartTime }
    } catch {
        return $null
    }
}

function Test-ParentAlive([object] $Identity) {
    if ($null -eq $Identity) { return $true }
    $parent = $null
    try { $parent = Get-Process -Id $Identity.ProcessId -ErrorAction Stop } catch { return $false }
    # StartTime can throw on a process we may not query. Unreadable is not proof
    # of death, so treat it as alive.
    try { return $parent.StartTime -eq $Identity.StartTime } catch { return $true }
}

# Depth-first, so a killed node cannot spawn another child on the way out. Each
# level is a FILTERED CIM query: enumerating every process on this box takes
# minutes when a build is running.
function Stop-ProcessTree([int] $RootPid) {
    if ($RootPid -le 0) { return }
    # Both failures below are EXPECTED during a teardown race — a compiler that
    # exits on its own between the enumeration and the kill is the normal case, not
    # an error. They are reported rather than swallowed so a kill that fails for a
    # real reason (access denied on an elevated child) leaves a trace instead of a
    # silently surviving process.
    $children = @()
    try { $children = @(Get-CimInstance Win32_Process -Filter "ParentProcessId=$RootPid" -ErrorAction Stop) }
    catch { Write-Verbose "[build-lock] could not enumerate children of ${RootPid}: $($_.Exception.Message)" }
    foreach ($child in $children) { Stop-ProcessTree ([int] $child.ProcessId) }
    try { Stop-Process -Id $RootPid -Force -ErrorAction Stop }
    catch { Write-Verbose "[build-lock] could not stop ${RootPid} (already gone?): $($_.Exception.Message)" }
}

$parentIdentity = if ($NoParentWatch) { $null } else { Get-ParentIdentity }

# Read the holder's metadata for reporting. Never throws; a null result just means
# "held, but we could not read who by" — it is NEVER grounds to take the lock.
function Read-HolderInfo([string] $Path = $lockPath) {
    try {
        $fs = [System.IO.File]::Open($Path, [System.IO.FileMode]::Open,
                                     [System.IO.FileAccess]::Read,
                                     [System.IO.FileShare]::ReadWrite)
        try {
            $sr = New-Object System.IO.StreamReader($fs)
            return $sr.ReadToEnd() | ConvertFrom-Json
        } finally { $fs.Dispose() }
    } catch { return $null }
}

function Read-ActiveHolderInfo {
    foreach ($path in (Get-KnownSlotPaths)) {
        if (-not (Test-SlotFree $path)) { return Read-HolderInfo $path }
    }
    return $null
}

# Is this slot free? Probe by attempting the same exclusive open the real acquire uses,
# then immediately closing it. A file's EXISTENCE says nothing — every slot file outlives
# its holder — so the handle is the only honest answer.
#
# Inherently a snapshot: someone can take the slot a microsecond later. That is fine for
# its one caller (an admission heuristic); it is never used to decide ownership, which
# remains the single atomic open in Get-SlotHandle.
function Test-SlotFree([string] $Path) {
    try {
        $fs = [System.IO.File]::Open($Path, [System.IO.FileMode]::OpenOrCreate,
                                     [System.IO.FileAccess]::Write,
                                     [System.IO.FileShare]::Read)
        $fs.Dispose()
        return $true
    } catch { return $false }
}

# Single atomic acquire: an exclusive write handle. FileShare.Read lets waiters read the
# metadata but NOT take ownership. Returns the open FileStream, or $null if held.
function Get-SlotHandle([string] $Path) {
    try {
        $fs = [System.IO.File]::Open($Path, [System.IO.FileMode]::OpenOrCreate,
                                     [System.IO.FileAccess]::Write,
                                     [System.IO.FileShare]::Read)
    } catch { return $null }
    try {
        $fs.SetLength(0)                                   # discard a previous holder's record
        $payload = @{ pid       = $me
                      parentPid = if ($null -ne $parentIdentity) { $parentIdentity.ProcessId } else { 0 }
                      acquired  = (Get-Date).ToString('o')
                      worktree  = $here
                      command   = $Command
                      exclusive = $exclusiveBuild } | ConvertTo-Json -Compress
        $bytes = [System.Text.Encoding]::UTF8.GetBytes($payload)
        $fs.Write($bytes, 0, $bytes.Length)
        $fs.Flush()
        return $fs
    } catch {
        $fs.Dispose()
        return $null
    }
}

# --- GPU timing gate --------------------------------------------------------
# Compiles count as contention for a timing run: a link eats the CPU time a GL host's frame
# time includes, so a capture taken beside a build is thrown away. The lock reads the fleet ledger
# (.claude/scripts/fleet.py, `gpu claim --kind timing`) and keeps this build out of the way of
# a timing run.
#
# Two things happen, both driven by `gpu.quiet` in the ledger (#2158), which exists only from the
# moment the run is ready to measure (`fleet.py gpu start`) until it ends:
#   * a build still WAITING for the lock is held off (Get-GpuTimingGate);
#   * a RUNNING build is frozen and resumed afterwards (Update-BuildPause, build-pause.ps1).
# The run's OWN worktree: its running build is never frozen, `gpu start` waits for it to end; its
# waiting build is held off like any other, or it would start compiling into its own worktree's
# measurement as soon as a slot came free. Between two runs of a chain (`release --hold-for`) it builds.
# Before that moment a timing claim holds nothing off: until #2158 the box was gated from the grant
# on, and builds and claims both waited for a run that could not start yet.
#
# A build that cannot be frozen (a configure, a script, too little memory; Get-PauseProblem) is
# waited for, so a claim that already holds the box keeps NEW builds of that kind off, however long the
# running ones take: its minutes have not started, so `since` + `minutes` is not its end. So does a
# claim made by a fleet.py older than #2158 (no `clock` field), for every build but its own worktree's.
#
# FAILS OPEN, LOUDLY. No ledger is the normal case (no claim). An unreadable ledger, an old-style
# claim more than -GpuGateGraceMinutes past its max (stale: the orchestrator's gpu-overdue row is
# where that is resolved), or a claim whose run has not started $UnstartedClaimMinutes after the fleet
# last saw it wait, lets the build through and says so once. A gate that can stall
# every worktree's build for a dead claim is worse than one contended capture.
function Get-FleetSlug {
    # Mirrors fleet.py slug_of: the branch without `feature/`, else the worktree directory name.
    $branch = ''
    try { $branch = (git -C $here rev-parse --abbrev-ref HEAD 2>$null | Out-String).Trim() } catch { }
    if ($branch -like 'feature/*') { return $branch.Substring(8) }
    $top = ''
    try { $top = (git -C $here rev-parse --show-toplevel 2>$null | Out-String).Trim() } catch { }
    if ($top) { return Split-Path -Leaf $top }
    return Split-Path -Leaf $here
}
$mySlug = Get-FleetSlug
$gpuGateNotes = @{}
$UnstartedClaimMinutes = 60   # fleet_gpu.START_LIMIT_MINUTES: the watcher takes such a grant back

function Write-GateNoteOnce([string] $Key, [string] $Text) {
    if (-not $script:gpuGateNotes.ContainsKey($Key)) {
        Write-Host $Text
        $script:gpuGateNotes[$Key] = $true
    }
}

# ISO-8601 text from the ledger: ConvertFrom-Json may already have made it a DateTime.
function ConvertTo-Moment($Value) {
    if ($Value -is [DateTime]) { return [DateTimeOffset] $Value }
    return [DateTimeOffset]::Parse([string] $Value, [Globalization.CultureInfo]::InvariantCulture)
}

function Get-Field($Object, [string] $Name) {
    # StrictMode makes a missing property a hard error, and this JSON comes off disk.
    if ($null -eq $Object -or $null -eq $Object.PSObject.Properties[$Name]) { return $null }
    return $Object.$Name
}

# The ledger's `gpu` object, $null when there is none. The ledger is ~500 KB and a build asks every
# few seconds, so it is parsed only when the file changed. Throws when it is unreadable.
$ledgerStamp = $null
$ledgerGpu   = $null
function Get-LedgerGpu {
    $file = [System.IO.FileInfo]::new($LedgerPath)
    if (-not $file.Exists) { $script:ledgerStamp = $null; $script:ledgerGpu = $null; return $null }
    $stamp = "$($file.LastWriteTimeUtc.Ticks)-$($file.Length)"
    if ($stamp -ne $script:ledgerStamp) {
        $script:ledgerGpu   = Get-Field (Get-Content -LiteralPath $LedgerPath -Raw -ErrorAction Stop | ConvertFrom-Json -ErrorAction Stop) 'gpu'
        $script:ledgerStamp = $stamp
    }
    return $script:ledgerGpu
}

# The claim's owner: its `for` when it has one (a side claim, `gpu claim <slug>-check --for <slug>`,
# #1920), else its slug, as fleet_gpu.owner(). A claim `pso --for render` is render's.
function Get-ClaimOwner($Claim) {
    $for = Get-Field $Claim 'for'
    if ($for) { return [string] $for }
    return [string] $Claim.slug
}

# A `--pid` claim ends when that process exits (fleet.py releases it at its next saving call). Until
# then the ledger still names it, so check the process here: a crashed timing run must not keep
# builds frozen or held off until its max runs out. The start token is the creation FILETIME
# fleet.py records, so a reused pid does not count.
function Test-ClaimProcessGone($Claim) {
    $claimPid = Get-Field $Claim 'pid'
    if (-not $claimPid) { return $false }
    try {
        $proc  = Get-Process -Id ([int] $claimPid) -ErrorAction Stop
        $start = Get-Field $Claim 'pid_start'
        if (-not $start) { return $false }
        try { return ($proc.StartTime.ToFileTimeUtc().ToString() -ne [string] $start) } catch { return $false }
    } catch { return $true }
}

# The quiet the ledger asks this build for right now, or $null: {Slug, Grant, End, Own}. `until` is
# its hard end, checked against this machine's clock, so it needs no fleet.py and no watcher to be
# running for builds to go on. A quiet whose claim is gone (an older fleet.py released it) is
# ignored; only a `handover` (the gap between two timing runs) stands without a claim.
# -Waiting: asked for a build that has not started. The run's own worktree's running build is exempt,
# in a handover too: that run waits for it, so freezing it would keep both from ending.
function Get-QuietRequest($Gpu, [switch] $Waiting) {
    $quiet = Get-Field $Gpu 'quiet'
    if ($null -eq $quiet) { return $null }
    $end = ConvertTo-Moment (Get-Field $quiet 'until')
    if ([DateTimeOffset]::Now -ge $end) { return $null }
    $slug  = [string] (Get-Field $quiet 'slug')
    $grant = [string] (Get-Field $quiet 'grant')
    if (Get-Field $quiet 'handover') {
        $own = (Get-ClaimOwner $quiet) -eq $mySlug
        if ($own -and -not $Waiting) { return $null }
    } else {
        $claim = $null
        foreach ($key in 'holder', 'co_holder') {
            $held = Get-Field $Gpu $key
            if ($null -ne $held -and [string] (Get-Field $held 'grant_id') -eq $grant) { $claim = $held }
        }
        if ($null -eq $claim) { return $null }
        $own = (Get-ClaimOwner $claim) -eq $mySlug
        if ($own -and (-not $Waiting -or (Get-Field $claim 'reserved_at'))) { return $null }
        if (Test-ClaimProcessGone $claim) {
            Write-GateNoteOnce "pidgone-$slug" "[build-lock] the timing GPU claim by $slug names process $($claim.pid), which has exited; not waiting for it (the next fleet.py status releases it)"
            return $null
        }
    }
    return [pscustomobject]@{ Slug = $slug; Grant = $grant; End = $end.ToLocalTime(); Own = $own }
}

# Why a build started now could not be frozen, or ''.
function Get-FreezeProblem {
    if ($pauseProblem) { return $pauseProblem }
    $free = [OloBuildPause]::FreeMemoryGB()
    if ($free -ge 0 -and $free -lt $PauseMinFreeGB) { return "under $PauseMinFreeGB GB is free, and a frozen build keeps its memory" }
    return ''
}

function New-GpuGate([string] $Slug, [string] $Text) { return [pscustomobject]@{ Slug = $Slug; Text = $Text } }

# What holds this WAITING build off right now, or $null: {Slug, Text}.
$heldUntil = 'a timing GPU claim by {0} holds the box until ~{1:HH:mm} (compiles count as contention for a timing run)'
function Get-GpuTimingGate {
    if ($IgnoreGpuClaim) { return $null }
    $gpu = $null
    try { $gpu = Get-LedgerGpu }
    catch {
        Write-GateNoteOnce 'unreadable' "[build-lock] WARNING: the fleet ledger $LedgerPath is unreadable ($($_.Exception.Message)); building without the GPU timing gate"
        return $null
    }
    if ($null -eq $gpu) { return $null }
    try {
        $quiet = Get-QuietRequest $gpu -Waiting
        if ($null -ne $quiet -and $quiet.Own) {
            return New-GpuGate $quiet.Slug ("this worktree's own timing GPU claim by $($quiet.Slug) measures until ~{0:HH:mm} at the latest, and this build would compile into its run; `fleet.py gpu release $($quiet.Slug)` first if the run needs it" -f $quiet.End)
        }
        if ($null -ne $quiet) { return New-GpuGate $quiet.Slug ($heldUntil -f $quiet.Slug, $quiet.End) }
        foreach ($key in 'holder', 'co_holder') {
            $claim = Get-Field $gpu $key
            if ($null -eq $claim -or [string] $claim.kind -ne 'timing') { continue }
            if ((Get-ClaimOwner $claim) -eq $mySlug) { continue }
            if (Test-ClaimProcessGone $claim) {
                Write-GateNoteOnce "pidgone-$($claim.slug)" "[build-lock] the timing GPU claim by $($claim.slug) names process $($claim.pid), which has exited; not waiting for it (the next fleet.py status releases it)"
                continue
            }
            $end  = (ConvertTo-Moment $claim.since).AddMinutes([double] $claim.minutes)
            $over = ([DateTimeOffset]::Now - $end).TotalMinutes
            # A `--hold-for` reservation ends at its end exactly (fleet.py drops it at its next
            # saving call): no grace, or a 30-min reservation would hold builds off for 60.
            $reserved = Get-Field $claim 'reserved_at'
            if ($reserved -and $over -ge 0) {
                Write-GateNoteOnce "reserved-$($claim.slug)" "[build-lock] the GPU reservation by $($claim.slug) between its runs has ended; not waiting for it"
                continue
            }
            if ((Get-Field $claim 'clock') -eq 'quiet') {
                # Its run started: `gpu.quiet` above decided. Not started: only a build it would have
                # to wait for waits, and not by its minutes, which count from its start.
                if ($null -ne (Get-Field $claim 'quiet_at')) { continue }
                $problem = Get-FreezeProblem
                if (-not $problem) { continue }
                $seen = ConvertTo-Moment $claim.since
                $waited = Get-Field $claim 'waited_at'
                if ($waited -and (ConvertTo-Moment $waited) -gt $seen) { $seen = ConvertTo-Moment $waited }
                $idle = ([DateTimeOffset]::Now - $seen).TotalMinutes
                if (-not $reserved -and $idle -ge $UnstartedClaimMinutes) {
                    Write-GateNoteOnce "unstarted-$($claim.slug)" ("[build-lock] WARNING: the timing GPU claim by $($claim.slug) has started no run for {0:N0} min and no fleet.py has seen it wait since; treating it as stale and building" -f $idle)
                    continue
                }
                return New-GpuGate $claim.slug "a timing GPU claim by $($claim.slug) waits for builds that cannot be frozen, and this one could not be either ($problem)"
            }
            if ($over -gt $GpuGateGraceMinutes) {
                Write-GateNoteOnce "stale-$($claim.slug)" ("[build-lock] WARNING: the timing GPU claim by $($claim.slug) ended {0:HH:mm}, {1:N0} min ago; treating it as stale and building. `fleet.py gpu status` / the orchestrator's gpu-overdue row resolves it." -f $end.ToLocalTime(), $over)
                continue
            }
            return New-GpuGate $claim.slug ($heldUntil -f $claim.slug, $end.ToLocalTime())
        }
    } catch {
        Write-GateNoteOnce 'badclaim' "[build-lock] WARNING: a GPU claim in $LedgerPath could not be read ($($_.Exception.Message)); building without the GPU timing gate"
    }
    return $null
}

# --- pausing this build for a timing run (#2158) ----------------------------
# Every part of -Command must be a build tool's own build. Anything else under the lock (a
# configure with its downloads, vcpkg, a test run, a script, WSL) is not frozen: it may hold a
# network connection or time something itself, and a WSL process is not ours to suspend. The trial
# behind this list is in docs/agent-rules/build-pause.md.
function Test-PausableCommand([string] $Cmd) {
    $build = '(?i)^(&\s*)?["'']?([^"'';|&]*[\\/])?(cmake(\.exe)?["'']?\s+--build\b|(ninja|msbuild)(\.exe)?["'']?(\s|$)|dotnet(\.exe)?["'']?\s+build\b)'
    $seen = $false
    foreach ($part in ($Cmd -split ';|&&|\|\||\r?\n')) {
        $part = $part.Trim()
        if (-not $part -or $part.StartsWith('#') -or $part -match '^\$env:\w+\s*=') { continue }
        if ($part -notmatch $build) { return $false }
        # The CTest targets run tests, with their own timeouts.
        if ($part -match '(?i)(--target|-t)\s+("?)(test|RUN_TESTS|check)\b') { return $false }
        $seen = $true
    }
    return $seen
}

$pause         = $null    # the OloBuildPause that can freeze this build
$pauseProblem  = ''       # why this build can never be frozen; '' = it can
$pausedFor     = $null    # the request it is frozen for: {Slug, Grant, End}
$pausedAt      = $null
$pausedSeconds = 0.0
$pauses        = @()
$pausedSlugs   = @()      # every run this pause covered: due runs share one
$ledgerMisses  = 0
$publishedState = $null
$pauseStateDir  = Join-Path $lockRoot 'olo-build-state'
$pauseStateFile = Join-Path $pauseStateDir "$me.json"

if ($IgnoreGpuClaim)                            { $pauseProblem = 'it runs with -IgnoreGpuClaim' }
elseif (-not (Test-PausableCommand $Command))   { $pauseProblem = 'its command is not a plain build' }
else {
    try {
        . (Join-Path $PSScriptRoot 'build-pause.ps1')
        $pause = [OloBuildPause]::new()
        # A build must own the processes that work for it: an MSBuild node left over from an earlier
        # build belongs to neither the lock nor this build, and would compile on through a pause.
        $env:MSBUILDDISABLENODEREUSE = '1'
    } catch {
        $pauseProblem = "this machine cannot freeze it: $($_.Exception.Message)"
        Write-Host "[build-lock] WARNING: $pauseProblem. A timing run has to wait for this build."
    }
}

# What fleet.py reads (lock-status.ps1 joins it to the slot by pid): can this build be frozen, and
# for which grant is it frozen now. Replaced atomically, and only when it changed.
function Publish-PauseState([string] $Problem) {
    $record = [ordered]@{ pid = $me; startTicks = $myStartTicks; worktree = $here
                          pausable = (-not $Problem); reason = $Problem
                          paused_grant = $(if ($pausedFor) { $pausedFor.Grant } else { $null })
                          paused_for   = $(if ($pausedFor) { $pausedFor.Slug } else { $null })
                          paused_at    = $(if ($pausedFor) { $pausedAt.ToString('o') } else { $null })
                          paused_until = $(if ($pausedFor) { $pausedFor.End.ToString('o') } else { $null }) } | ConvertTo-Json -Compress
    if ($record -eq $script:publishedState -and (Test-Path -LiteralPath $pauseStateFile)) { return }
    try {
        [void] [System.IO.Directory]::CreateDirectory($pauseStateDir)
        [System.IO.File]::WriteAllText("$pauseStateFile.tmp", $record)
        try { [System.IO.File]::Move("$pauseStateFile.tmp", $pauseStateFile, $true) }
        catch {
            # Windows replaces no file that someone reads, but it deletes one: a build that goes on must
            # not be on record as frozen until the next look.
            [System.IO.File]::Delete($pauseStateFile)
            [System.IO.File]::Move("$pauseStateFile.tmp", $pauseStateFile, $true)
        }
        $script:publishedState = $record
    } catch {
        Write-GateNoteOnce 'state' "[build-lock] WARNING: cannot publish the pause state ($($_.Exception.Message)); a timing run will wait for this build"
    }
}

function Remove-PauseState {
    foreach ($file in $pauseStateFile, "$pauseStateFile.tmp") {
        try { [System.IO.File]::Delete($file) } catch { Write-Verbose "[build-lock] $($_.Exception.Message)" }
    }
}

# A lock script that was killed leaves its record. fleet.py ignores it (the pid is gone); this only
# keeps the folder from filling up.
function Remove-DeadPauseStates {
    foreach ($file in @(Get-ChildItem -LiteralPath $pauseStateDir -File -ErrorAction SilentlyContinue)) {
        $owner = 0
        if ([int]::TryParse(($file.Name -split '\.')[0], [ref] $owner) -and -not (Get-Process -Id $owner -ErrorAction SilentlyContinue)) {
            try { [System.IO.File]::Delete($file.FullName) } catch { Write-Verbose "[build-lock] $($_.Exception.Message)" }
        }
    }
}

function Resume-Build([string] $Why) {
    if ($null -eq $pausedFor) { return }
    $pause.Thaw()
    $seconds = [math]::Round(((Get-Date) - $pausedAt).TotalSeconds, 1)
    $script:pausedSeconds += $seconds
    $script:pauses += @{ for = ($pausedSlugs -join ', '); at = $pausedAt.ToString('o'); s = $seconds; why = $Why }
    Write-Host ("[build-lock] resumed after {0:N1} min frozen: {1}" -f ($seconds / 60), $Why)
    $script:pausedFor   = $null
    $script:pausedSlugs = @()
}

# One look at the ledger, from the loop that waits for the build. Freezes the build while a timing
# run wants quiet and resumes it as soon as nothing does. The lease is renewed on every look while
# frozen, so a lock script that stops looking loses it and the build runs on (build-pause.ps1).
# Returns the seconds until the next look.
function Update-BuildPause {
    if ($null -eq $pause) { Publish-PauseState $pauseProblem; return $ParentPollSeconds }
    if ($null -ne $pausedFor -and $pause.LeaseExpired) {
        Resume-Build 'the lease ran out (this script was not scheduled for 2 min)'
    }
    $want = $null
    try {
        $want = Get-QuietRequest (Get-LedgerGpu)
        $script:ledgerMisses = 0
    } catch {
        # fleet.py replaces the file atomically, so one failed read is a passing file lock.
        $script:ledgerMisses++
        if ($null -ne $pausedFor -and $ledgerMisses -lt 3) { $want = $pausedFor }
        else { Write-GateNoteOnce 'pauseledger' "[build-lock] WARNING: the fleet ledger $LedgerPath is unreadable ($($_.Exception.Message)); building on without pausing for timing runs" }
    }
    if ($null -eq $want) {
        Resume-Build 'no timing run wants the box'
        Publish-PauseState (Get-FreezeProblem)
        return $ParentPollSeconds
    }
    if ($null -eq $pausedFor) {
        $problem = Get-FreezeProblem
        if ($problem) {
            Write-GateNoteOnce "memory-$($want.Grant)" "[build-lock] $($want.Slug) wants to measure, but ${problem}: building on, the run waits"
            Publish-PauseState $problem
            return $ParentPollSeconds
        }
    }
    try { $count = $pause.Freeze(120, $pauseStateFile) }
    catch {
        # Freeze() resumed everything before it threw. A timed step ends in seconds: look again soon.
        $reason = $_.Exception.GetBaseException().Message
        Resume-Build $reason
        Write-GateNoteOnce "blocked-$($want.Grant)-$reason" "[build-lock] $($want.Slug) wants to measure; not frozen yet: $reason"
        Publish-PauseState $reason
        return 1
    }
    if ($null -eq $pausedFor) {
        $script:pausedAt = Get-Date
        Write-Host ("[build-lock] paused: $count build processes frozen while $($want.Slug) measures, until ~{0:HH:mm} at the latest. Nothing is lost; the build goes on by itself." -f $want.End)
    }
    $script:pausedFor = $want
    if ($pausedSlugs -notcontains $want.Slug) { $script:pausedSlugs += $want.Slug }
    Publish-PauseState ''
    return [math]::Min($ParentPollSeconds, 5)
}

# --- acquire ----------------------------------------------------------------
$deadline  = (Get-Date).AddMinutes($TimeoutMinutes)
$announced = $false
$lock      = $null
$myStartTicks = Get-MyStartTicks
# Published before the slot is taken: `gpu start` must never see this build without knowing whether
# it can be frozen.
Remove-DeadPauseStates
Publish-PauseState $pauseProblem
$additionalLocks = @()
$exclusiveBuild = ($MaxConcurrent -eq 1) -or -not (Test-CachedTreeCommand $Command)
$waitStart = Get-Date
# Who we were first blocked behind, for reconstructing contention chains offline.
$blockedByPid      = $null
$blockedByWorktree = $null
$lastPos           = -1
# Which slot we ended up in (0 = the sole slot under the original mutex behaviour).
$slotIndex          = 0
# Announce a concurrency refusal ONCE, not on every 15s poll.
$concurrencyRefused = $false
$admissionWarned = $false

# Take a ticket BEFORE the first attempt, so arrival order is recorded even if we
# get the lock immediately.
$myTicket          = Add-QueueTicket
$queueAheadAtStart = Get-QueueAhead

$gpuGateSlug     = $null   # the timing claim we are waiting behind, if any
$gpuGateText     = $null   # what we said about it
$gpuGatedSeconds = 0
$keptTicks       = 0

try {
    while ($null -eq $lock) {
        # A waiter held off by a timing claim steps OUT of the queue: its ticket would otherwise
        # keep a build that may run (a freezable one, behind a claim not started) from running. It
        # re-enters at its original arrival time once the claim ends. The wait does not count
        # against -TimeoutMinutes: a night's timing run outlasts it, and that is not a wedge.
        $gate = Get-GpuTimingGate
        if ($null -ne $gate) {
            if ($null -ne $script:myTicket) { $keptTicks = $script:myEnqueuedTicks; Remove-QueueTicket }
            if ($gpuGateText -ne $gate.Text) {
                Write-Host "[build-lock] waiting — $($gate.Text); this build starts when it is over. -IgnoreGpuClaim only on the owner's word."
                $gpuGateSlug = $gate.Slug
                $gpuGateText = $gate.Text
            }
            $deadline = $deadline.AddSeconds($PollSeconds)
            $gpuGatedSeconds += $PollSeconds
            Start-Sleep -Seconds $PollSeconds
            continue
        }
        if ($null -ne $gpuGateSlug) {
            Write-Host "[build-lock] the timing GPU claim by $gpuGateSlug is over; rejoining the build queue at the original arrival time"
            $gpuGateSlug = $gpuGateText = $null
            $script:myTicket = Add-QueueTicket $keptTicks
        }
        $ahead = Get-QueueAhead
        # The head of the queue attempts slot 0; the next $MaxConcurrent-1 waiters may
        # attempt a further slot. $null = the queue could not be trusted, so we race
        # exactly as the original implementation did.
        #
        # Not past an exclusive waiter (#1386). An exclusive request needs EVERY slot free
        # at once; a cached waiter behind it that took whichever slot freed first kept that
        # moment from ever arriving. A 2026-10-09 measurement window queued at the head
        # while two other worktrees took 15:01 and 15:03 slots behind it.
        $behindExclusive = $null -ne $ahead -and $ahead -gt 0 -and $script:exclusiveWaiterAhead
        if ($null -eq $ahead -or ($ahead -lt $MaxConcurrent -and -not $behindExclusive)) {
            # Serialize admission plus acquisition: otherwise two arrivals can
            # both observe an idle machine and then take different slots.
            $admission = $null
            try {
                $admission = [IO.File]::Open($admissionPath, [IO.FileMode]::OpenOrCreate,
                                            [IO.FileAccess]::Write, [IO.FileShare]::Read)
            } catch {
                if (-not $admissionWarned) {
                    Write-Host "[build-lock] admission lock unavailable: $($_.Exception.Message)"
                    $admissionWarned = $true
                }
            }
            if ($null -ne $admission) {
                try {
                    $reason = ''
                    if (Test-ConcurrencyAdmissible ([ref] $reason)) {
                        if ($exclusiveBuild) {
                            $reserved = @()
                            foreach ($path in (Get-KnownSlotPaths)) {
                                $handle = Get-SlotHandle $path
                                if ($null -eq $handle) {
                                    foreach ($owned in $reserved) { $owned.Dispose() }
                                    $reserved = @()
                                    break
                                }
                                $reserved += $handle
                            }
                            if ($reserved.Count -gt 0) {
                                $lock = $reserved[0]
                                $additionalLocks = @($reserved | Select-Object -Skip 1)
                                $slotIndex = 0
                            }
                        } else {
                            for ($slot = 0; $slot -lt $slotPaths.Count; $slot++) {
                                $lock = Get-SlotHandle $slotPaths[$slot]
                                if ($null -ne $lock) { $slotIndex = $slot; break }
                            }
                        }
                        if ($null -ne $lock) {
                            # Re-read the gate now that the slot record is published (#1920):
                            # a timing claim promoted between the check at the top of this
                            # loop and here would otherwise see no build (`gpu claim --wait`
                            # samples the slots) while this one starts compiling into its run.
                            # From here on the promotion sees this slot and waits for it.
                            if ($null -eq (Get-GpuTimingGate)) { break }
                            $lock.Dispose()
                            foreach ($owned in $additionalLocks) { $owned.Dispose() }
                            $lock = $null
                            $additionalLocks = @()
                        }
                    } elseif (-not $concurrencyRefused) {
                        Write-Host "[build-lock] not building alongside the current build -- $reason"
                        $concurrencyRefused = $true
                    }
                } finally { $admission.Dispose() }
            }
        }

        # Re-announce whenever our position changes, so a waiting session can see
        # the queue draining instead of staring at one unchanging line. Knowing the
        # wait is bounded is most of the value of this queue.
        if (-not $announced -or ($null -ne $ahead -and $ahead -ne $lastPos)) {
            $info = Read-ActiveHolderInfo
            $posText = if ($null -eq $ahead) { 'position unknown (racing)' }
                       elseif ($ahead -eq 0)  { 'next in line' }
                       else                   { "$ahead ahead of us" }
            if ($null -ne $info) {
                Write-Host "[build-lock] waiting — $posText; held by pid=$($info.pid) in $($info.worktree)"
                if (-not $announced) { try { $blockedByPid = $info.pid; $blockedByWorktree = $info.worktree } catch { } }
            } else {
                Write-Host "[build-lock] waiting — $posText; held (holder metadata unreadable)"
            }
            $announced = $true
            if ($null -ne $ahead) { $lastPos = $ahead }
        }

        # Stand down if this worktree has queued a newer request (see Test-Superseded).
        if (Test-Superseded) {
            Write-Host "[build-lock] superseded — a newer build was queued for $here; standing down so the slot is not spent on a stale tree"
            Write-BuildMetric @{ event    = 'superseded'
                                 pid      = $me
                                 worktree = $here
                                 command  = $Command
                                 wait_s   = [math]::Round(((Get-Date) - $waitStart).TotalSeconds, 1) }
            Remove-QueueTicket
            exit 0
        }

        if ((Get-Date) -gt $deadline) {
            $info = Read-ActiveHolderInfo
            $who  = if ($null -ne $info) { "pid=$($info.pid) ($($info.worktree))" } else { "an unidentified holder" }
            # Only when queue depth alone would have admitted us is the exclusive ticket the cause.
            $heldByExclusive = $behindExclusive -and $null -ne $ahead -and $ahead -lt $MaxConcurrent
            if ($heldByExclusive) { $who = "the exclusive request pid=$($script:exclusiveWaiterPid) queued ahead of us (current holder $who)" }
            Write-BuildMetric @{ event      = 'timeout'
                                 pid        = $me
                                 worktree   = $here
                                 command    = $Command
                                 wait_s     = [math]::Round(((Get-Date) - $waitStart).TotalSeconds, 1)
                                 queue_ahead_at_start = $queueAheadAtStart
                                 queue_ahead_at_end   = $ahead
                                 blocked_by_pid      = $blockedByPid
                                 blocked_by_worktree = $blockedByWorktree
                                 behind_exclusive_pid = $(if ($heldByExclusive) { $script:exclusiveWaiterPid } else { $null }) }
            $advice = if ($heldByExclusive) { 'Check whether that request is still making progress before touching the holder.' }
                      else { 'A build that has held the lock this long is wedged — investigate it rather than overriding.' }
            throw "[build-lock] timed out after ${TimeoutMinutes}m waiting for $who. $advice"
        }
        Start-Sleep -Seconds $PollSeconds
    }
} finally {
    # Our turn is over the moment we hold the handle (or give up) — a ticket left
    # behind would stall every waiter until the reaper noticed we were gone.
    Remove-QueueTicket
    if ($null -eq $lock) { Remove-PauseState }
}

$waitSeconds  = [math]::Round(((Get-Date) - $waitStart).TotalSeconds, 1)
$freeGbAtHold = Get-FreeMemoryGB
$holdStart    = Get-Date

# Parallelism is decided HERE, not by the caller: only at acquire time do we know what
# the machine actually looks like. -1 opts out entirely and runs $Command verbatim.
#
# How many builds are live right now, us included — a slot we cannot open is one somebody
# else is in. Recomputed here rather than reused from admission, because we may have sat
# in the queue for a while since then.
$activeBuilds = 1
foreach ($p in (Get-KnownSlotPaths)) {
    if ($exclusiveBuild) { break } # all held slots belong to this one request
    if ($p -eq $slotPaths[$slotIndex]) { continue }        # our own, already counted
    if ((Test-Path $p) -and -not (Test-SlotFree $p)) { $activeBuilds++ }
}

$effectiveCommand = $Command
$effectiveJobs    = $null
if ($Jobs -ge 0) {
    $effectiveJobs = if ($Jobs -gt 0) { $Jobs } else { Get-AdaptiveJobs $activeBuilds }
    $effectiveCommand = Set-CommandJobs $Command $effectiveJobs
    if ($effectiveCommand -ne $Command) {
        Write-Host "[build-lock] parallelism: -j$effectiveJobs (free ${freeGbAtHold} GB); rewrote the caller's flag"
    } else {
        Write-Host "[build-lock] parallelism: -j$effectiveJobs (free ${freeGbAtHold} GB) via CMAKE_BUILD_PARALLEL_LEVEL"
    }
    # Covers commands that carry no explicit flag. An explicit flag outranks it, which
    # is why the rewrite above exists as well.
    $env:CMAKE_BUILD_PARALLEL_LEVEL = "$effectiveJobs"
}

# --- run the build under the lock ------------------------------------------
$slotText = if ($slotPaths.Count -gt 1) { " slot=$slotIndex of $($slotPaths.Count), $activeBuilds building" } else { '' }
Write-Host "[build-lock] acquired (pid=$me)$slotText -> $Command"

# The compiler cache only pays off if you actually build the tree it lives in, and the
# default path of least resistance is the one that does not. Measured 2026-08-20: three
# worktrees ran 58 minutes of builds between them at a 0% hit rate, every command aimed
# at `build/`, while ccache sat at exactly the call count from the previous day. The
# Visual Studio generator ignores CMAKE_<LANG>_COMPILER_LAUNCHER, so a `build/` tree can
# never cache however the tools are configured -- it is not a misconfiguration to fix,
# it is the wrong tree. A nudge rather than a rewrite: switching trees mid-task costs one
# cold build, so it is the caller's call to make, not ours to force.
if (-not (Test-CachedTreeCommand $Command)) {
    Write-Host "[build-lock] note: this targets an uncached tree — no compiler cache (the VS generator ignores launchers), and it can never take a 2nd concurrent slot."
    Write-Host "[build-lock]       the cached tree is ~3.5x faster warm (12m04s -> 3m23s measured): cmake --preset dev-cached, then build 'build-cached'."
}

# The build runs as a CHILD process rather than inline, so the parent watch gets
# to look between waits. $Command reaches it through a temp script file: it
# routinely carries quotes, semicolons and `&&`, and re-quoting that into an
# argument string is exactly how quoting bugs get introduced.
#
# Consequence worth knowing: the child inherits our stdout/stderr HANDLES, so
# OS-level redirection (`... > build.log 2>&1`) still captures the build output,
# but an in-process PowerShell pipeline (`... | Tee-Object`) no longer sees it.
$runner     = [System.Diagnostics.Process]::GetCurrentProcess().MainModule.FileName
$scriptFile = Join-Path ([System.IO.Path]::GetTempPath()) "olo-build-lock-$me.ps1"
Set-Content -LiteralPath $scriptFile -Encoding UTF8 -Value @"
`$global:LASTEXITCODE = 0
$effectiveCommand
exit `$LASTEXITCODE
"@

$exit     = 1
$orphaned = $false
try {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName         = $runner
    $psi.Arguments        = "-NoProfile -File `"$scriptFile`""
    $psi.WorkingDirectory = $here
    $psi.UseShellExecute  = $false          # inherit this process's console handles
    $child = [System.Diagnostics.Process]::Start($psi)

    $missedPolls = 0
    $nextLook = [math]::Min($ParentPollSeconds, 5)
    while (-not $child.WaitForExit($nextLook * 1000)) {
        $nextLook = Update-BuildPause
        if (Test-ParentAlive $parentIdentity) { $missedPolls = 0; continue }
        $missedPolls++
        if ($missedPolls -lt $ParentGracePolls) { continue }

        Write-Host "[build-lock] the process that launched this build (pid=$($parentIdentity.ProcessId)) is gone — killing the orphaned build tree and releasing the lock"
        $orphaned = $true
        Resume-Build 'its session is gone, so it is stopped'
        Stop-ProcessTree $child.Id
        [void] $child.WaitForExit(30000)
        break
    }
    # An orphaned build did not succeed, whatever the kill happened to report.
    if (-not $orphaned -and $child.HasExited) { $exit = $child.ExitCode }
} finally {
    # First: however this block was reached, the build must not stay frozen.
    Resume-Build 'the build ended'
    if ($null -ne $pause) { $pause.Dispose() }
    # Releasing IS closing the handle — only the owner can do it, by construction.
    # The file itself is left in place; the next acquirer truncates and rewrites it.
    $lock.Dispose()
    foreach ($owned in $additionalLocks) { $owned.Dispose() }
    Remove-PauseState
    Write-Host "[build-lock] released (pid=$me)"
    Remove-Item -LiteralPath $scriptFile -Force -ErrorAction SilentlyContinue
    # Written AFTER the release so a slow/failed metrics write can never delay it.
    Write-BuildMetric @{ event    = 'build'
                         pid      = $me
                         worktree = $here
                         command  = $Command
                         wait_s   = $waitSeconds
                         hold_s   = [math]::Round(((Get-Date) - $holdStart).TotalSeconds, 1)
                         exit     = $exit
                         orphaned = $orphaned
                         contended           = $announced
                         queue_ahead_at_start = $queueAheadAtStart
                         jobs                = $effectiveJobs
                         priority            = [bool] $Priority
                         slot                = $slotIndex
                         active_builds       = $activeBuilds
                         cached_tree         = (Test-CachedTreeCommand $Command)
                         free_gb_at_acquire  = $freeGbAtHold
                         free_gb_at_release  = (Get-FreeMemoryGB)
                         blocked_by_pid      = $blockedByPid
                         blocked_by_worktree = $blockedByWorktree
                         gpu_gate_s          = $gpuGatedSeconds
                         # hold_s includes these: the build's own time is hold_s - paused_s.
                         paused_s            = [math]::Round($pausedSeconds, 1)
                         pauses              = @($pauses)
                         pause_problem       = $pauseProblem }
}

# A cached tree that came back green still has to prove it recorded header dependencies.
# Issue #858: a compiler-cache hit that restores the object but not its dependency file
# leaves ninja with a `#deps 0` record, and that TU is then never rebuilt when a header it
# includes changes -- silently, forever, with the build staying green the whole time. The
# check is a `ninja -t deps` read, costs about a second, and runs only after a SUCCESSFUL
# build of a cached tree (a failed build's records are not meaningful, and an uncached
# `build/` tree has no launcher in front of the compiler to lose anything). It never
# changes the exit status: the build's own status is what callers act on, and a warning
# that could fail an otherwise-good build would just get worked around.
if ($exit -eq 0 -and -not $orphaned -and (Test-CachedTreeCommand $Command)) {
    $depsCheck = Join-Path $here 'scripts/Check-NinjaHeaderDeps.ps1'
    $cachedDir = Join-Path $here 'build-cached'
    if ((Test-Path -LiteralPath $depsCheck) -and (Test-Path -LiteralPath $cachedDir)) {
        # Pass the config we actually built. The tree is Ninja MULTI-CONFIG, so the check
        # has to load the matching build-<Config>.ninja: `ninja -t deps` dumps the whole
        # log either way, but the per-object `ninja -t query` it uses to trace a zero-dep
        # record back to its source only finds edges present in the loaded file. Reading
        # build-Debug.ninja after a Release build would fail to trace every Release object
        # and report them as broken. Fall back to the check's own Debug default.
        $cfgMatch = [regex]::Match($Command, '(?i)(?:^|\s)--config[\s=]+([A-Za-z0-9_]+)')
        $depsArgs = @('-NoProfile', '-File', $depsCheck, '-BuildDir', $cachedDir)
        if ($cfgMatch.Success) { $depsArgs += @('-Config', $cfgMatch.Groups[1].Value) }
        try { & $runner @depsArgs | Out-Host }
        catch { Write-Host "[build-lock] header-dependency check could not run: $($_.Exception.Message)" }
    }
}

# Propagate the BUILD's status, never the release's — see task-loop.md Phase 2.
exit $exit
