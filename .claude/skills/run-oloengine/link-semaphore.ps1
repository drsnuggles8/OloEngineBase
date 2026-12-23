<#
  Cross-worktree link throttle. Wraps ONE linker invocation in a global semaphore.

  Linking the full static engine is the memory spike, not compiling. Measured 2026-08-19
  by deliberately running several worktrees' builds concurrently with the build mutex
  bypassed, sampling every 15s:

      1 concurrent linker  -> avg 41.2 GiB in use
      2 concurrent linkers -> avg 43.4 GiB, max 55.3     peak COMPILERS across the run: 2
      3 concurrent linkers -> 59.1 GiB, 4.7 GiB free     (+11.3 GiB inside one 15s sample)

  Three linkers took a 64 GB host to within 4.7 GiB of nothing while the peak compiler
  count was only two -- so the spike is not about compile lanes at all.

  CMake's OLO_LINK_JOBS Ninja job pool already caps this, but it is scoped to ONE BUILD
  TREE. N concurrent trees get up to N x OLO_LINK_JOBS linkers and the pool cannot see
  it. That is the gap this closes: the semaphore is named at the OS level, so every
  worktree, every build tree and every generator contend for the SAME permits.

  WHY N NAMED MUTEXES, not one named semaphore, and not a lock file. A file-based scheme
  has to answer "is the holder still alive?", and every wrong answer is either a stolen
  permit (two linkers that should not overlap) or a leaked one (a permit nobody can ever
  take again). A kernel object avoids that -- but only a MUTEX does, because only a mutex
  has an OWNER.

  A Windows semaphore's count is not owned by anyone: `ReleaseSemaphore` is never
  implicit, so a holder that is killed never gives its permit back. The first version of
  this script used one semaphore and a test appeared to show the permit being reclaimed
  after a hard kill -- but that test had only ONE holder, so killing it dropped the last
  handle, the kernel destroyed the object, and the next process created a fresh one with
  a full count. MEASURED with a second process keeping the object alive, the permit
  leaked: the next linker waited out the entire fail-open timeout. That is not
  hypothetical here, because build-lock.ps1 kills whole build trees (Stop-ProcessTree)
  when it detects an orphaned build, so killed linkers are a normal code path. Each one
  would have burned a permit permanently, silently degrading the throttle to nothing.

  A mutex is owned by the thread that took it. If that thread dies without releasing, the
  next waiter is handed the mutex along with an AbandonedMutexException -- acquisition
  SUCCEEDS and is merely flagged. So N mutexes give N permits with automatic reclamation,
  which is the property a semaphore only appeared to have.

  FAILS OPEN, ALWAYS. If the semaphore cannot be created, or the wait times out, the link
  runs anyway. A throttle that can fail a build is worse than no throttle: unthrottled
  means "slower, maybe tight on memory", while a stuck throttle means "no build in any
  worktree ever completes again".

  NO param() BLOCK ON PURPOSE. Linker command lines are full of tokens PowerShell's
  parameter binder would try to interpret -- `-o`, `/OUT:...`, and a bare `--` (which
  binds as an ambiguous parameter NAME and kills the invocation). A script with no
  param() receives every token verbatim in $args, which is the only reliable way to
  forward an arbitrary command. Configuration therefore comes from the environment:

      OLO_LINK_SEMAPHORE_SLOTS     permits; default 2, <=0 disables the throttle
      OLO_LINK_SEMAPHORE_TIMEOUT   seconds to wait before linking anyway; default 1800
      OLO_LINK_SEMAPHORE_NAMESPACE mutex name prefix; default OloEngine.Link.v2 (tests use their own)
      OLO_LINK_BIG_TARGETS         comma-separated output names that link the whole static engine;
                                   default OloEditor,OloRuntime,OloServer,OloEngine-Tests; empty
                                   disables the big-link rule

  ONE BIG LINK AT A TIME. Two permits were measured safe for the links of 2026-08 (avg 43.4 GiB,
  max 55.3). The engine's final links have grown since: on 2026-11-30 one
  `ninja OloEditor OloEngine-Tests` ran both at once, 16.5 + 11.8 GiB, beside another worktree's
  build, and Claude Code's memory reaper killed other worktrees' builds three times that night
  (#1890). Two of those links still fit the permit count, so the permits alone could not stop it.
  A link whose output is one of OLO_LINK_BIG_TARGETS therefore also takes the single
  "<namespace>.big" mutex, FIRST, so a big link waiting for its turn holds no ordinary permit and
  small links keep flowing. Same ownership and fail-open rules as the permits.

  Used as a CMake linker launcher, not by hand -- see cmake/LinkSemaphore.cmake.
#>

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Continue'

$cmd = @($args)
# Tolerate a leading `--` if some caller inserts one; we never require it.
if ($cmd.Count -gt 0 -and $cmd[0] -eq '--') { $cmd = @($cmd[1..($cmd.Count - 1)]) }
if ($cmd.Count -eq 0) {
    Write-Error "[link-semaphore] no linker command was passed"
    exit 1
}

function Get-IntSetting([string] $Name, [int] $Default) {
    $raw = [Environment]::GetEnvironmentVariable($Name)
    if ([string]::IsNullOrWhiteSpace($raw)) { return $Default }
    $parsed = 0
    if ([int]::TryParse($raw, [ref] $parsed)) { return $parsed }
    return $Default
}

$slots   = Get-IntSetting 'OLO_LINK_SEMAPHORE_SLOTS'   2
$timeout = Get-IntSetting 'OLO_LINK_SEMAPHORE_TIMEOUT' 1800
$namespace = [Environment]::GetEnvironmentVariable('OLO_LINK_SEMAPHORE_NAMESPACE')
if ([string]::IsNullOrWhiteSpace($namespace)) { $namespace = 'OloEngine.Link.v2' }

# The link's output file: `/out:<path>` (lld-link, link.exe; CMake's vs_link_exe forwards it
# after `--`) or `-o <path>`. Returns $null when the command names none.
function Get-LinkOutput([object[]] $Tokens) {
    $out = $null
    for ($i = 0; $i -lt $Tokens.Count; $i++) {
        $t = [string] $Tokens[$i]
        if ($t -match '^[/-](?i:out):(.+)$') { $out = $Matches[1] }
        elseif ($t -eq '-o' -and $i + 1 -lt $Tokens.Count) { $out = [string] $Tokens[$i + 1] }
    }
    return $out
}

# True when the output is one of OLO_LINK_BIG_TARGETS (default: everything that links the
# whole static engine). Matching is on the file name without its extension, case-insensitive.
function Test-BigLink([object[]] $Tokens) {
    $raw = [Environment]::GetEnvironmentVariable('OLO_LINK_BIG_TARGETS')
    if ($null -eq $raw) { $raw = 'OloEditor,OloRuntime,OloServer,OloEngine-Tests' }
    $names = @($raw -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ })
    if ($names.Count -eq 0) { return $false }
    $out = Get-LinkOutput $Tokens
    if (-not $out) { return $false }
    $leaf = [System.IO.Path]::GetFileNameWithoutExtension(($out -replace '"', ''))
    return [bool] ($names | Where-Object { $_ -ieq $leaf })
}

# WaitAny caps the handle count -- a limit the old single-semaphore design did not have,
# so it must be handled rather than inherited. Past the cap the wait THROWS and we fall
# through to "unavailable", i.e. every link runs unthrottled: a nonsense-high value would
# silently disable the throttle rather than loosen it.
#
# 63, not 64: the documented limit is 64, but on an STA thread it is 64 minus one reserved
# handle, and PowerShell hosts do run STA. Measured -- clamping to 64 still threw
# "must be less than or equal to 63". Any value near this is already far past useful; the
# measured safe ceiling on this host is 2.
if ($slots -gt 63) {
    Write-Host "[link-semaphore] OLO_LINK_SEMAPHORE_SLOTS=$slots exceeds the wait-handle limit -- clamping to 63"
    $slots = 63
}

# Waits for one of $Handles for up to $timeout seconds of time this process was RUNNING, in slices of
# a quarter second. build-lock.ps1 freezes a whole build while a GPU timing run measures (#2158), and a
# wait whose time runs out meanwhile would let every frozen waiter link at once on resume. A slice the
# process was frozen in comes back late and does not count at all, or a freeze in the last one would end
# the wait. Windows does not tell a process that it was suspended, so a freeze of under half a second
# looks like a late slice and can cost up to that slice.
# Returns the index, or WaitTimeout; an AbandonedMutexException passes through to the caller.
function Wait-Permit([System.Threading.WaitHandle[]] $Handles) {
    $waited = 0
    $clock = [System.Diagnostics.Stopwatch]::new()
    while ($true) {
        $slice = [math]::Max(0, [math]::Min(0.25, $timeout - $waited))
        $clock.Restart()
        $index = [System.Threading.WaitHandle]::WaitAny($Handles, [TimeSpan]::FromSeconds($slice))
        if ($index -ne [System.Threading.WaitHandle]::WaitTimeout) { return $index }
        if ($clock.Elapsed.TotalSeconds -lt $slice + 0.25) { $waited += $slice }
        if ($waited -ge $timeout) { return $index }
    }
}

$mutexes  = @()
$acquired = -1          # index of the permit we hold; -1 = none
$bigMutex = $null
$bigHeld  = $false

# The big-link mutex comes FIRST, before an ordinary permit: a big link waiting its turn then
# holds nothing small links need. Same fail-open and abandonment rules as the permits below.
if ($slots -gt 0 -and (Test-BigLink $cmd)) {
    try {
        $created = $false
        $bigMutex = New-Object System.Threading.Mutex($false, "$namespace.big", ([ref] $created))
        try {
            $bigHeld = $bigMutex.WaitOne(0)
            if (-not $bigHeld) {
                Write-Host "[link-semaphore] another big link is running -- waiting (one engine-sized link at a time)"
                $bigHeld = (Wait-Permit @($bigMutex)) -eq 0
            }
        } catch [System.Threading.AbandonedMutexException] {
            $bigHeld = $true
            Write-Host "[link-semaphore] reclaimed the big-link permit from a process that died holding it"
        }
        if (-not $bigHeld) {
            Write-Host "[link-semaphore] timed out after ${timeout}s waiting for the big-link permit -- linking anyway (fail-open)"
        }
    } catch {
        Write-Host "[link-semaphore] big-link permit unavailable ($($_.Exception.Message)) -- not serialising this link"
        $bigHeld = $false
    }
}

if ($slots -gt 0) {
    try {
        # "Global\" would span logon sessions but needs SeCreateGlobalPrivilege; the hazard
        # is this user's own concurrent worktrees, so the per-session namespace is the right
        # scope and needs no elevation.
        for ($i = 0; $i -lt $slots; $i++) {
            $created = $false
            $mutexes += New-Object System.Threading.Mutex($false, "$namespace.$i", ([ref] $created))
        }
        # WaitAny takes the FIRST free permit rather than queueing on a particular one, so
        # permits stay interchangeable and no linker waits behind a specific slot.
        try {
            $acquired = Wait-Permit $mutexes
        } catch [System.Threading.AbandonedMutexException] {
            # The previous owner died without releasing. THE MUTEX IS OURS -- an abandoned
            # wait is a successful acquisition that also reports the abandonment. This is
            # the whole reason for mutexes over a semaphore; treat it as a normal acquire.
            $acquired = $_.Exception.MutexIndex
            if ($acquired -lt 0) {
                # Documented to carry the index for a WaitAny, but if it ever does not we
                # cannot know which mutex we hold, and releasing the wrong one would be
                # worse than not throttling. Fail open.
                Write-Host "[link-semaphore] a permit was abandoned but its index is unknown -- linking unthrottled"
            } else {
                Write-Host "[link-semaphore] reclaimed permit $acquired from a process that died holding it"
            }
        }
        if ($acquired -eq [System.Threading.WaitHandle]::WaitTimeout) {
            $acquired = -1
            Write-Host "[link-semaphore] timed out after ${timeout}s waiting for a permit -- linking anyway (fail-open)"
        }
    } catch {
        Write-Host "[link-semaphore] unavailable ($($_.Exception.Message)) -- linking unthrottled"
        $acquired = -1
    }
}

$code = 1
try {
    $exe  = $cmd[0]
    $rest = if ($cmd.Count -gt 1) { $cmd[1..($cmd.Count - 1)] } else { @() }
    # Distinguishing "the linker ran and returned N" from "the linker never started" needs
    # a sentinel: on a launch failure $LASTEXITCODE keeps whatever it held before, which
    # can easily be 0 -- reporting SUCCESS for a link that never happened. Clearing it
    # first makes "still null" mean "no native command ran".
    $global:LASTEXITCODE = $null
    if ($env:OLO_LINK_METRICS_DIR) {
        & pwsh -NoProfile -File (Join-Path $PSScriptRoot '../../../scripts/measure-link.ps1') $exe @rest
    } else {
        & $exe @rest
    }
    $ranOk = $?
    if ($null -eq $LASTEXITCODE) {
        # Nothing native executed. $? is then the only signal we have.
        $code = if ($ranOk) { 0 } else { 1 }
    } else {
        # A real exit code, propagated verbatim -- NOT collapsed via $?, which is merely
        # $false for any non-zero status and would turn a 42 into a 1.
        $code = $LASTEXITCODE
    }
} catch {
    # `&` on a missing executable throws rather than setting an exit code.
    Write-Host "[link-semaphore] failed to launch '$($cmd[0])': $($_.Exception.Message)"
    $code = 1
} finally {
    if ($acquired -ge 0) {
        # Release ONLY the permit we actually took, and only from the thread that took it
        # (a mutex may not be released by another thread). Releasing one we never held
        # throws, and releasing the wrong index would hand a permit to nobody.
        try { $mutexes[$acquired].ReleaseMutex() } catch { }
    }
    foreach ($m in $mutexes) { try { $m.Dispose() } catch { } }
    if ($bigHeld) { try { $bigMutex.ReleaseMutex() } catch { } }
    if ($null -ne $bigMutex) { try { $bigMutex.Dispose() } catch { } }
}

exit $code
