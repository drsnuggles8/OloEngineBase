<#
.SYNOPSIS
  Read-only snapshot of the cross-worktree build lock, as JSON, for the olo-fleet mod.

.DESCRIPTION
  Held-ness is the OS handle, not the file (build-lock.ps1: every slot file outlives its
  holder), so a slot is probed the way build-lock.ps1 probes it: an open that refuses to
  share writing fails while a holder has its write handle open. The probe closes at once.
  Records are read with every kind of sharing, so a read never blocks the build that writes,
  replaces or deletes one.

  A queue ticket is live when its pid is running and was started when the ticket says
  (pids are recycled on Windows). Everything fails soft: an unreadable file is reported,
  never thrown.

.PARAMETER CommonDir
  The git common directory that holds the lock. Left out, it is the one of the repository this
  script lies in. Not a mandatory parameter: PowerShell asks for a missing one at the keyboard, and
  a worker with nobody at it then waits for ever.
#>
param([string] $CommonDir)

$ErrorActionPreference = 'Stop'

if (-not $CommonDir) {
    $CommonDir = git -C $PSScriptRoot rev-parse --path-format=absolute --git-common-dir
    if ($LASTEXITCODE -ne 0 -or -not $CommonDir) {
        throw "lock-status.ps1: git names no common directory for $PSScriptRoot; pass -CommonDir."
    }
}

function Read-Shared([string] $Path) {
    try {
        $fs = [System.IO.File]::Open($Path, 'Open', 'Read', 'ReadWrite, Delete')
        try { return (New-Object System.IO.StreamReader($fs)).ReadToEnd() } finally { $fs.Dispose() }
    } catch { return $null }
}

# ConvertFrom-Json turns an ISO timestamp into a DateTime; hand it back as ISO, not in the
# locale's format, so the reader can parse it. In whole seconds: the 7 fraction digits of 'o' are an
# error to Python before 3.11, and `gpu start` died of it with its clock already running.
function Format-Stamp($Value) {
    if ($Value -is [datetime]) { return $Value.ToString('yyyy-MM-ddTHH:mm:sszzz', [cultureinfo]::InvariantCulture) }
    return [string]$Value
}

function Test-Held([string] $Path) {
    try {
        $fs = [System.IO.File]::Open($Path, 'Open', 'Read', 'Read')
        $fs.Dispose()
        return $false
    } catch [System.IO.IOException] {
        return $true
    } catch {
        return $false
    }
}

# What a build published about freezing it for a timing run (build-lock.ps1, #2158). $null for a
# build-lock.ps1 older than that, or a record left by a process that is gone: the build then counts
# as one that cannot be frozen. The start time pins the pid.
function Read-PauseState($Record) {
    if (-not $Record) { return $null }
    try {
        $state = (Read-Shared (Join-Path $CommonDir "olo-build-state/$([int]$Record.pid).json")) | ConvertFrom-Json
        if ((Get-Process -Id ([int]$Record.pid) -ErrorAction Stop).StartTime.Ticks -ne [long]$state.startTicks) { return $null }
        return $state
    } catch { return $null }
}

$slots = @()
$slotFiles = @(Join-Path $CommonDir 'olo-build.lock') +
    @(Get-ChildItem -LiteralPath $CommonDir -Filter 'olo-build.slot*.lock' -ErrorAction SilentlyContinue |
      Where-Object { $_.Name -match '^olo-build\.slot[0-9]+\.lock$' } | Sort-Object Name | ForEach-Object FullName)
foreach ($file in $slotFiles) {
    if (-not (Test-Path -LiteralPath $file)) { continue }
    $held = Test-Held $file
    $record = $null
    if ($held) {
        $text = Read-Shared $file
        if ($text) { try { $record = $text | ConvertFrom-Json } catch { $record = $null } }
    }
    $pause = Read-PauseState $record
    $slots += [ordered]@{
        pid          = if ($record) { $record.pid } else { $null }
        pausable     = [bool]($pause -and $pause.pausable)
        pause_reason = if ($pause) { [string]$pause.reason } elseif ($record) { 'its build-lock.ps1 is older than #2158' } else { $null }
        paused_grant = if ($pause) { $pause.paused_grant } else { $null }
        paused_for   = if ($pause) { $pause.paused_for } else { $null }
        paused_at    = if ($pause -and $pause.paused_at) { Format-Stamp $pause.paused_at } else { $null }
        paused_until = if ($pause -and $pause.paused_until) { Format-Stamp $pause.paused_until } else { $null }
        name     = [System.IO.Path]::GetFileName($file)
        held     = $held
        worktree = if ($record) { [string]$record.worktree } else { $null }
        command  = if ($record) { [string]$record.command } else { $null }
        acquired = if ($record) { Format-Stamp $record.acquired } else { $null }
    }
}

$queue = @()
$queueDir = Join-Path $CommonDir 'olo-build-queue'
if (Test-Path -LiteralPath $queueDir) {
    foreach ($ticket in Get-ChildItem -LiteralPath $queueDir -Filter '*.json' | Sort-Object Name) {
        $t = $null
        try { $t = (Read-Shared $ticket.FullName) | ConvertFrom-Json } catch { continue }
        if (-not $t) { continue }
        $alive = $false
        try {
            $p = Get-Process -Id ([int]$t.pid) -ErrorAction Stop
            # startTicks is the waiter's own StartTime.Ticks; allow two seconds of skew.
            $alive = [math]::Abs($p.StartTime.Ticks - [long]$t.startTicks) -lt 20000000
        } catch { $alive = $false }
        $queue += [ordered]@{
            worktree = [string]$t.worktree
            command  = [string]$t.command
            enqueued = Format-Stamp $t.enqueuedText
            alive    = $alive
        }
    }
}

[ordered]@{ slots = @($slots); queue = @($queue) } | ConvertTo-Json -Depth 4 -Compress
