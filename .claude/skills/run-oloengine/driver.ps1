#requires -version 5.1
<#
.SYNOPSIS
  Launch and screenshot an OloEngine GUI binary (OloEditor / OloRuntime) on Windows.

  This is the agent-facing harness for the run-oloengine skill. OloEditor is a
  native GLFW + OpenGL 4.6 + ImGui desktop app, so there is no DOM and no
  Playwright/chromium handle. Instead we drive it through the Win32 window
  manager: launch the process with the correct working directory, wait for its
  top-level window to appear, bring it to the foreground, and capture the
  DWM-composited pixels with GDI BitBlt (PrintWindow as a fallback).

.EXAMPLE
  # One-shot: build must already exist. Launch, wait, screenshot, kill.
  pwsh -File driver.ps1 -Action capture

.EXAMPLE
  # Leave it running for interactive poking, then shoot / stop by stored PID.
  pwsh -File driver.ps1 -Action launch
  pwsh -File driver.ps1 -Action shot -Out shots/again.png
  pwsh -File driver.ps1 -Action stop
#>
[CmdletBinding()]
param(
    [ValidateSet('capture', 'launch', 'shot', 'stop', 'attach')]
    [string]$Action = 'capture',

    [ValidateSet('OloEditor', 'OloRuntime')]
    [string]$Target = 'OloEditor',

    [ValidateSet('Debug', 'Release', 'Dist')]
    [string]$Config = 'Debug',

    [string]$Exe,                       # explicit exe path; overrides the templated lookup
    [string]$Out,                       # output PNG path (default: shots/<Target>-<Config>.png)
    [int]$WaitSeconds = 60,             # max wait for the window to appear (GL init can be slow)
    [int]$SettleSeconds = 30,           # render-settle delay; the editor warms up 42 PBR shaders first
    [int]$ProcId = 0,                   # for shot/stop against an already-running process
    [switch]$KeepOpen,                  # capture: leave the app running afterwards
    [int]$McpPort = 0,                  # attach: override the per-worktree MCP port (0 = derive from worktree path)
    [string]$McpName,                   # attach: override the MCP server name (default 'oloeditor' for the relay, oloeditor-<port> with -DirectMcp)
    [switch]$DirectMcp,                 # attach: register this editor's own URL and token instead of the relay (dead after the next restart)
    # attach: start the session at MCP write consent 'Allow all' via OLO_MCP_ALLOW_WRITES.
    # Needed for any mutating olo_* tool (olo_scene_open, olo_renderer_settings_set, ...):
    # the consent control is an ImGui radio group, so a detached launch has nobody to
    # click it and every write is refused. Off by default -- an agent should ask for
    # writes deliberately, not get them by accident.
    [switch]$AllowWrites,
    # attach: which tools tools/list ADVERTISES (issue #1124). The editor defaults to
    # 'core' -- a curated set plus the olo_capability / olo_tool_search /
    # olo_tool_describe / olo_tool_execute gateway -- because the full catalogue is
    # ~270 KB / ~68k tokens of schemas before the session asks anything. Every tool
    # stays CALLABLE by name under every profile; this only changes what a client sees
    # when it lists. Pass 'full' for a session that would rather pay the tokens than
    # discover, or 'toolset' with -McpToolsets.
    [ValidateSet('', 'core', 'toolset', 'full')]
    [string]$ToolProfile = '',
    # attach: with -ToolProfile toolset, the toolsets to list on top of the core set,
    # e.g. 'render,physics'. Names come from olo_capability's catalogue.
    [string]$McpToolsets = '',
    # 'print' (default) uses PrintWindow -> captures THIS window's own surface even
    # when occluded/not focused. 'screen' BitBlts the desktop at the window rect and
    # only works if OloEditor is genuinely the top-most visible window (it usually is
    # NOT, because a background process cannot steal foreground on Windows).
    [ValidateSet('print', 'screen')]
    [string]$Method = 'print',

    # Backend selection, forwarded to the app as `--rhi=<value>`. Without this
    # the driver could only ever launch the default (OpenGL), so any Vulkan
    # session had to be started by hand outside the driver -- losing the log
    # snapshot, the window wait and the capture path with it. Empty = let the
    # app pick (config file, then OpenGL).
    [ValidateSet('', 'opengl', 'vulkan')]
    [string]$Rhi = ''
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

# --- Win32 plumbing -------------------------------------------------------
if (-not ('WinShot' -as [type])) {
    Add-Type @'
using System;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;

public static class WinShot {
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int n);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr l);
    [DllImport("dwmapi.dll")] public static extern int DwmGetWindowAttribute(IntPtr h, int attr, out RECT r, int size);

    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }

    // Largest visible top-level window owned by the given process id (0 = none).
    public static IntPtr MainWindowForPid(uint target) {
        IntPtr best = IntPtr.Zero; long bestArea = 0;
        EnumWindows((h, l) => {
            uint pid; GetWindowThreadProcessId(h, out pid);
            if (pid == target && IsWindowVisible(h)) {
                RECT r; GetWindowRect(h, out r);
                long area = (long)(r.Right - r.Left) * (r.Bottom - r.Top);
                if (((r.Right - r.Left) > 200 && (r.Bottom - r.Top) > 200 || IsIconic(h)) && area > bestArea) {
                    bestArea = area; best = h;
                }
            }
            return true;
        }, IntPtr.Zero);
        return best;
    }
}
'@
}

$DWMWA_EXTENDED_FRAME_BOUNDS = 9
$SW_RESTORE = 9
$rectSize = [System.Runtime.InteropServices.Marshal]::SizeOf([type]'WinShot+RECT')

# Un-minimize a window, but ONLY if it is actually iconified (issue #607).
#
# Why this matters far beyond cosmetics: while the editor window is iconified
# Application::Run skips the whole `if (!m_Minimized)` block, so EditorLayer::OnUpdate
# never runs. Nothing increments the frame counter, and DrainMcpInputQueue never
# drains — every olo_input_inject then returns "still in flight (N frame(s) left)"
# forever, and olo_screenshot keeps returning HTTP 200 with the LAST frame drawn
# before the minimize, which reads as "the camera didn't move" rather than "the
# editor is asleep". MarshalRead still works (game-thread tasks are pumped before
# that guard), so every read tool answers normally — which is exactly what makes the
# failure look like a renderer bug instead of a window-state one.
#
# SW_RESTORE rather than SW_SHOWNOACTIVATE: SW_RESTORE returns a minimized window to
# its PREVIOUS state (a maximized editor comes back maximized), whereas
# SW_SHOWNOACTIVATE would silently un-maximize it. The guard keeps this a no-op for
# an already-visible window, so an attach never steals foreground from the user
# unless the window genuinely needed rescuing.
function Restore-WindowIfIconified {
    param($hwnd)
    if ($null -eq $hwnd -or $hwnd -eq [IntPtr]::Zero) { return $false }
    if (-not [WinShot]::IsIconic($hwnd)) { return $false }
    [WinShot]::ShowWindow($hwnd, $SW_RESTORE) | Out-Null
    [WinShot]::SetForegroundWindow($hwnd) | Out-Null
    return $true
}

function Resolve-RepoRoot {
    (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
}

function Resolve-Exe {
    param($repo)
    if ($Exe) { return $Exe }
    $templated = Join-Path $repo "bin\$Config\$Target\$Target.exe"
    if (Test-Path $templated) { return $templated }
    # Fallback: search both output trees for the freshest matching exe.
    $hit = Get-ChildItem -Recurse -Path (Join-Path $repo 'bin'), (Join-Path $repo 'build') `
        -Filter "$Target.exe" -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if ($hit) { return $hit.FullName }
    throw "Could not find $Target.exe. Build it first: cmake --build build --target $Target --config $Config --parallel  (looked for $templated)"
}

# Locate dumpbin.exe from the latest VS install (via vswhere). Returns $null if
# not found — the DLL diagnostic below then degrades to "skipped".
function Find-Dumpbin {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { return $null }
    $vs = & $vswhere -latest -property installationPath 2>$null
    if (-not $vs) { return $null }
    $db = Get-ChildItem "$vs\VC\Tools\MSVC\*\bin\Hostx64\x64\dumpbin.exe" -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending | Select-Object -First 1
    if ($db) { return $db.FullName }
    return $null
}

# Imported DLLs of $exePath that cannot be resolved against the loader search path
# (exe dir, System32/SysWOW64, PATH). API-set stubs (api-ms-win-*, ext-ms-*) are
# skipped — the OS resolves those. This is exactly the "which DLL is missing?"
# answer behind a STATUS_DLL_NOT_FOUND (0xC0000135) early exit.
function Get-UnresolvedDlls {
    param($exePath)
    $dumpbin = Find-Dumpbin
    if (-not $dumpbin) { return $null }   # cannot determine
    $out = & $dumpbin /dependents $exePath 2>$null
    $deps = $out | Select-String -Pattern '^\s+(\S+\.dll)\s*$' |
        ForEach-Object { $_.Matches[0].Groups[1].Value }
    if (-not $deps) { return @() }
    $exeDir = Split-Path $exePath
    $searchDirs = @($exeDir, "$env:SystemRoot\System32", "$env:SystemRoot\SysWOW64") +
        ($env:PATH -split ';' | Where-Object { $_ })
    $missing = @()
    foreach ($d in $deps) {
        if ($d -like 'api-ms-win-*' -or $d -like 'ext-ms-*') { continue }
        $found = $false
        foreach ($dir in $searchDirs) {
            if ($dir -and (Test-Path (Join-Path $dir $d) -ErrorAction SilentlyContinue)) { $found = $true; break }
        }
        if (-not $found) { $missing += $d }
    }
    return $missing
}

function Get-WindowRectFor {
    param($hwnd)
    $r = New-Object WinShot+RECT
    $hr = [WinShot]::DwmGetWindowAttribute($hwnd, $DWMWA_EXTENDED_FRAME_BOUNDS, [ref]$r, $rectSize)
    if ($hr -ne 0) { [WinShot]::GetWindowRect($hwnd, [ref]$r) | Out-Null }
    return $r
}

function Save-Shot {
    param($hwnd, $path)
    # The window can be minimized during the settle delay. Keep its HWND and
    # require a complete visible settle interval before reading its surface.
    [WinShot]::ShowWindow($hwnd, $SW_RESTORE) | Out-Null
    [WinShot]::SetForegroundWindow($hwnd) | Out-Null
    $settling = [System.Diagnostics.Stopwatch]::StartNew()
    $visibleSince = 0.0
    $settleLimit = 3 * [math]::Max(1, $SettleSeconds)
    while ($settling.Elapsed.TotalSeconds - $visibleSince -lt $SettleSeconds) {
        if ($settling.Elapsed.TotalSeconds -ge $settleLimit) {
            throw 'Window did not remain visible during capture settling'
        }
        if ([WinShot]::IsIconic($hwnd) -or -not [WinShot]::IsWindowVisible($hwnd)) {
            [WinShot]::ShowWindow($hwnd, $SW_RESTORE) | Out-Null
            [WinShot]::SetForegroundWindow($hwnd) | Out-Null
            $visibleSince = $settling.Elapsed.TotalSeconds
        }
        Start-Sleep -Milliseconds 100
    }
    if ([WinShot]::IsIconic($hwnd) -or -not [WinShot]::IsWindowVisible($hwnd)) {
        throw 'Window did not remain visible during capture settling'
    }

    $r = Get-WindowRectFor $hwnd
    if ([WinShot]::IsIconic($hwnd) -or -not [WinShot]::IsWindowVisible($hwnd)) { throw 'Window minimized or hidden before capture' }
    $w = $r.Right - $r.Left; $h = $r.Bottom - $r.Top
    if ($w -le 0 -or $h -le 0) { throw "Window has zero size ($w x $h)" }

    $bmp = New-Object System.Drawing.Bitmap $w, $h
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    if ($Method -eq 'print') {
        $hdc = $g.GetHdc()
        [WinShot]::PrintWindow($hwnd, $hdc, 2) | Out-Null   # PW_RENDERFULLCONTENT
        $g.ReleaseHdc($hdc)
    }
    else {
        $g.CopyFromScreen($r.Left, $r.Top, 0, 0, (New-Object System.Drawing.Size($w, $h)))
    }
    if ([WinShot]::IsIconic($hwnd) -or -not [WinShot]::IsWindowVisible($hwnd)) {
        $g.Dispose(); $bmp.Dispose()
        throw 'Window minimized or hidden during capture'
    }
    New-Item -ItemType Directory -Force -Path (Split-Path $path) | Out-Null
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)

    # Cheap blank-frame check: sample a 16x16 grid, report mean + spread so the
    # caller knows whether the capture actually has content (a black/uniform
    # frame usually means the session is non-interactive or the window is hidden).
    $sum = 0.0; $sumSq = 0.0; $n = 0
    for ($yy = 0; $yy -lt 16; $yy++) {
        for ($xx = 0; $xx -lt 16; $xx++) {
            $px = $bmp.GetPixel([int]($xx * ($w - 1) / 15), [int]($yy * ($h - 1) / 15))
            $lum = ($px.R + $px.G + $px.B) / 3.0
            $sum += $lum; $sumSq += $lum * $lum; $n++
        }
    }
    $g.Dispose(); $bmp.Dispose()
    $mean = $sum / $n
    $std = [math]::Sqrt([math]::Max(0, ($sumSq / $n) - ($mean * $mean)))
    [pscustomobject]@{ Path = $path; Width = $w; Height = $h; MeanLum = [math]::Round($mean, 1); StdLum = [math]::Round($std, 1) }
}

function Start-Editor {
    param($exePath, $workDir, [bool]$detached)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exePath
    $psi.WorkingDirectory = $workDir
    if ($Rhi) {
        # EditorLayer parses argv for `--rhi=`; anything it does not recognise
        # is treated as a project path, so pass the flag verbatim.
        $psi.Arguments = "--rhi=$Rhi"
    }
    # detached (launch): ShellExecute starts it outside this script's process
    # tree so it survives this script exiting. inline (capture): a child we kill
    # ourselves before exiting. The editor has no console window either way
    # (Windows-subsystem link, #2007); its log is OloEngine.log, snapshotted per run.
    $psi.UseShellExecute = $detached
    return [System.Diagnostics.Process]::Start($psi)
}

function Wait-Window {
    param($proc, $timeoutSec, $exePath)
    $deadline = (Get-Date).AddSeconds($timeoutSec)
    while ((Get-Date) -lt $deadline) {
        if ($proc.HasExited) {
            $msg = "Process exited early (exit code $($proc.ExitCode)) before a window appeared."
            if ($proc.ExitCode -eq -1073741515) {
                $msg += " Exit code 0xC0000135 = STATUS_DLL_NOT_FOUND: a required DLL is missing from the loader search path."
            }
            if ($exePath) {
                $missing = $null
                $dllCheckError = $null
                try { $missing = Get-UnresolvedDlls $exePath }
                catch { $dllCheckError = $_.Exception.Message }
                if ($dllCheckError) {
                    $msg += "`n(DLL dependency check failed: $dllCheckError)"
                }
                elseif ($null -eq $missing) {
                    $msg += " (dumpbin not found — cannot list imports; install the VC++ toolset to enable this diagnostic.)"
                }
                elseif ($missing.Count -gt 0) {
                    $msg += "`nUnresolved DLL imports: " + ($missing -join ', ')
                }
            }
            $msg += " Check OloEditor/OloEngine.log."
            throw $msg
        }
        $proc.Refresh()
        $h = $proc.MainWindowHandle
        if ($h -ne [IntPtr]::Zero) { return $h }
        $h = [WinShot]::MainWindowForPid([uint32]$proc.Id)
        if ($h -ne [IntPtr]::Zero) { return $h }
        Start-Sleep -Milliseconds 500
    }
    throw "Window for $Target did not appear within $timeoutSec s"
}

# Read OloEngine.log even while the editor still holds it open (shared read).
# The editor truncates this file on every launch, so we snapshot it per run.
function Read-EngineLog {
    param($workDir)
    $src = Join-Path $workDir 'OloEngine.log'
    if (-not (Test-Path $src)) { return $null }
    try {
        $fs = [System.IO.File]::Open($src, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
        $sr = New-Object System.IO.StreamReader($fs)
        $text = $sr.ReadToEnd()
        $sr.Close(); $fs.Close()
        return $text
    }
    catch { return $null }
}

# Snapshot OloEngine.log next to the screenshot (foo.png -> foo.log). Returns the path.
function Save-Log {
    param($workDir, $pngPath)
    $text = Read-EngineLog $workDir
    if ($null -eq $text) { return $null }
    $dest = [System.IO.Path]::ChangeExtension($pngPath, '.log')
    New-Item -ItemType Directory -Force -Path (Split-Path $dest) | Out-Null
    Set-Content -Path $dest -Value $text -NoNewline
    return $dest
}

function Write-LogTail {
    param($workDir, $n = 30)
    $text = Read-EngineLog $workDir
    if ($null -eq $text) { Write-Output "(no OloEngine.log found in $workDir)"; return }
    Write-Output "---- last $n lines of $workDir\OloEngine.log ----"
    ($text -split "`r?`n") | Select-Object -Last $n | Write-Output
}

# --- MCP auto-attach (per-worktree isolation, issue #316) -----------------
# Each worktree gets a STABLE, distinct MCP port + discovery file + server name
# derived from its path, so parallel editor sessions never collide on the single
# default port / the single legacy discovery file. The engine honours
# OLO_MCP_PORT and OLO_MCP_DISCOVERY_FILE (see McpServer::DiscoveryFilePath).

# Deterministic per-worktree port in [20000, 59999], stable across launches and
# sessions. .NET's String.GetHashCode is per-process randomized, so we hash the
# path bytes with MD5 ourselves (any stable hash would do — this is not security).
function Get-WorktreePort {
    param($repo)
    $md5 = [System.Security.Cryptography.MD5]::Create()
    try {
        $bytes = [System.Text.Encoding]::UTF8.GetBytes($repo.ToLowerInvariant())
        $hash = $md5.ComputeHash($bytes)
    }
    finally { $md5.Dispose() }
    $val = ([int]$hash[0] -shl 8) -bor [int]$hash[1]   # 0..65535
    return 20000 + ($val % 40000)
}

# Block until the editor writes its discovery JSON (host/port/token/url), parse it,
# and return the object. Retries through partial writes (best-effort ConvertFrom-Json).
function Wait-Discovery {
    param($path, $timeoutSec = 30)
    $deadline = (Get-Date).AddSeconds($timeoutSec)
    while ((Get-Date) -lt $deadline) {
        if (Test-Path $path) {
            try {
                $obj = Get-Content $path -Raw | ConvertFrom-Json
                if ($obj.url -and $obj.token) { return $obj }
            }
            catch { } # file caught mid-write; retry
        }
        Start-Sleep -Milliseconds 300
    }
    throw "MCP discovery file did not appear at $path within $timeoutSec s. Is OLO_MCP_AUTOSTART honoured? Check OloEditor/OloEngine.log for an [MCP] bind error."
}

# Register the running server with Claude Code via `claude mcp add` (idempotent:
# drops any stale same-named registration first). Returns $true on success; if the
# `claude` CLI is unavailable, prints the ready-to-paste command and returns $false.
function Register-Mcp {
    param($name, $url, $token)
    $claude = Get-Command claude -ErrorAction SilentlyContinue
    $manual = "claude mcp add --transport http $name $url --header `"Authorization: Bearer $token`""
    if (-not $claude) {
        Write-Warning "`claude` CLI not found on PATH — register manually:`n  $manual"
        return $false
    }
    & claude mcp remove $name 2>$null | Out-Null   # idempotent
    & claude mcp add --transport http $name $url --header "Authorization: Bearer $token" 2>&1 | Write-Output
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "`claude mcp add` failed (exit $LASTEXITCODE). Register manually:`n  $manual"
        return $false
    }
    return $true
}

# The relay (`oloctl relay`, docs/adr/0028) is one registration for every worktree and
# every editor restart: it finds the editor of the checkout the session runs in. The
# registration names a file, so the relay runs from a per-user copy that outlives the
# worktree it was built in. Returns that path, or $null when oloctl is not built.
function Install-Relay {
    param($repo, $config)
    $built = @($config, 'Release', 'Debug') | Select-Object -Unique |
        ForEach-Object { Join-Path $repo "bin\$_\oloctl\oloctl.exe" } |
        Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $built) { return $null }
    $dir = Join-Path $env:LOCALAPPDATA 'OloEngine\mcp-relay'
    $installed = Join-Path $dir 'oloctl.exe'
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    # Copies a running relay kept alive last time; still-running ones stay.
    Get-ChildItem $dir -Filter 'oloctl.old-*.exe' | Remove-Item -Force -ErrorAction SilentlyContinue
    # Only a newer build replaces it: worktrees on older branches attach too.
    if (-not (Test-Path $installed) -or (Get-Item $built).LastWriteTimeUtc -gt (Get-Item $installed).LastWriteTimeUtc) {
        # Windows will not overwrite a running program, but it will rename one.
        if (Test-Path $installed) { Move-Item $installed (Join-Path $dir "oloctl.old-$PID.exe") -Force }
        Copy-Item $built $installed
    }
    return $installed
}

# Register the relay once. Returns $true when it is registered, now or already.
function Register-Relay {
    param($name, $relayPath)
    $manual = "claude mcp add $name -- `"$relayPath`" relay"
    if (-not (Get-Command claude -ErrorAction SilentlyContinue)) {
        Write-Warning "`claude` CLI not found on PATH. Register manually:`n  $manual"
        return $false
    }
    $existing = (& claude mcp get $name 2>$null) -join "`n"
    if ($LASTEXITCODE -eq 0 -and $existing.Contains($relayPath)) { return $true }
    & claude mcp remove $name 2>$null | Out-Null
    & claude mcp add $name -- $relayPath relay 2>&1 | Write-Host
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "`claude mcp add` failed (exit $LASTEXITCODE). Register manually:`n  $manual"
        return $false
    }
    return $true
}

# --- main -----------------------------------------------------------------
$repo = Resolve-RepoRoot
$workDir = Join-Path $repo 'OloEditor'          # editor & runtime resolve assets relative to here
$skillDir = $PSScriptRoot
$pidFile = Join-Path $skillDir 'shots\.pid'
$mcpFile = Join-Path $skillDir 'shots\.mcp'   # attach: <name>\n<discoveryPath> for stop cleanup
if (-not $Out) { $Out = Join-Path $skillDir "shots\$Target-$Config.png" }

switch ($Action) {
    'launch' {
        $exePath = Resolve-Exe $repo
        $proc = Start-Editor $exePath $workDir $true   # detached: survives this script
        $hwnd = Wait-Window $proc $WaitSeconds $exePath
        New-Item -ItemType Directory -Force -Path (Split-Path $pidFile) | Out-Null
        Set-Content -Path $pidFile -Value $proc.Id
        Write-Output "LAUNCHED $Target pid=$($proc.Id) hwnd=$hwnd (left running; use -Action shot / stop)"
    }
    'capture' {
        $exePath = Resolve-Exe $repo
        Write-Output "Launching $exePath (cwd=$workDir)"
        $proc = Start-Editor $exePath $workDir $false  # inline: log streams here, we kill it
        try {
            $hwnd = Wait-Window $proc $WaitSeconds $exePath
            $info = Save-Shot $hwnd $Out
            $info | Format-List | Out-String | Write-Output
            if ($info.StdLum -lt 3) {
                Write-Warning "Capture looks nearly uniform (StdLum=$($info.StdLum)). The session may be non-interactive/RDP-disconnected, or the window is occluded. Try -Method print."
            }
        }
        catch {
            Write-Warning "Capture failed: $($_.Exception.Message)"
            Write-LogTail $workDir 30
            throw
        }
        finally {
            if (-not $KeepOpen) {
                if (-not $proc.HasExited) { $proc.Kill(); $proc.WaitForExit(3000) | Out-Null }
                $log = Save-Log $workDir $Out
                if ($log) { Write-Output "Log snapshot: $log" }
                Write-Output "Stopped $Target (pid=$($proc.Id))"
            }
            else {
                New-Item -ItemType Directory -Force -Path (Split-Path $pidFile) | Out-Null
                Set-Content -Path $pidFile -Value $proc.Id
                $log = Save-Log $workDir $Out
                if ($log) { Write-Output "Log snapshot (live): $log" }
                Write-Output "Left $Target running (pid=$($proc.Id))"
            }
        }
    }
    'shot' {
        if (-not $ProcId) {
            if (Test-Path $pidFile) { $ProcId = [int](Get-Content $pidFile | Select-Object -First 1) }
            else { throw "No -ProcId given and no $pidFile. Launch with -Action launch first." }
        }
        $hwnd = [WinShot]::MainWindowForPid([uint32]$ProcId)
        if ($hwnd -eq [IntPtr]::Zero) { throw "No visible window for pid $ProcId" }
        $info = Save-Shot $hwnd $Out
        $info | Format-List | Out-String | Write-Output
        $log = Save-Log $workDir $Out
        if ($log) { Write-Output "Log snapshot (live): $log" }
    }
    'attach' {
        # Launch the editor detached with its MCP diagnostics server auto-started on
        # this worktree's dedicated port + discovery file, then register it with
        # Claude Code so the olo_* tools become available in the session. The
        # registration is the relay's unless -DirectMcp asks for this editor's own.
        $exePath = Resolve-Exe $repo
        $port = if ($McpPort -gt 0) { $McpPort } else { Get-WorktreePort $repo }
        # Name the discovery file (and a direct MCP server) after the PORT (itself a stable
        # full-path hash), not the worktree leaf dir. Two worktrees sharing a leaf
        # name at different paths would otherwise get distinct ports but the SAME
        # discovery file + MCP name and silently clobber each other — re-introducing
        # the collision this feature prevents. The port disambiguates by full path.
        $relayPath = if ($DirectMcp) { $null } else { Install-Relay $repo $Config }
        if (-not $DirectMcp -and -not $relayPath) {
            Write-Warning "oloctl is not built (target 'oloctl'), so this attach registers the editor directly: the registration dies with this editor. Build oloctl and attach again for one that survives restarts."
        }
        $name = if ($McpName) { $McpName } elseif ($relayPath) { 'oloeditor' } else { "oloeditor-$port" }
        $discoveryPath = Join-Path $env:TEMP "oloengine-mcp-$port.json"

        # Drop any stale discovery file so Wait-Discovery only returns this run's.
        Remove-Item $discoveryPath -ErrorAction SilentlyContinue

        # The editor reads these on init (EditorLayer) + when writing the discovery
        # file (McpServer::DiscoveryFilePath). A detached ShellExecute launch inherits
        # this process's environment, so set them here and clean up afterwards.
        $env:OLO_MCP_AUTOSTART = '1'
        $env:OLO_MCP_PORT = "$port"
        $env:OLO_MCP_DISCOVERY_FILE = $discoveryPath
        # Only meaningful alongside OLO_MCP_AUTOSTART and only BEFORE launch: the
        # editor reads it inside the autostart block, after Start() succeeds. Setting
        # it on an already-running editor does nothing.
        if ($AllowWrites) { $env:OLO_MCP_ALLOW_WRITES = '1' }
        if ($ToolProfile) { $env:OLO_MCP_TOOL_PROFILE = $ToolProfile }
        if ($McpToolsets) { $env:OLO_MCP_TOOLSETS = $McpToolsets }
        try {
            $proc = Start-Editor $exePath $workDir $true   # detached: survives this script
            $hwnd = Wait-Window $proc $WaitSeconds $exePath
        }
        finally {
            Remove-Item Env:OLO_MCP_AUTOSTART, Env:OLO_MCP_PORT, Env:OLO_MCP_DISCOVERY_FILE, Env:OLO_MCP_ALLOW_WRITES, Env:OLO_MCP_TOOL_PROFILE, Env:OLO_MCP_TOOLSETS -ErrorAction SilentlyContinue
        }

        New-Item -ItemType Directory -Force -Path (Split-Path $pidFile) | Out-Null
        Set-Content -Path $pidFile -Value $proc.Id
        Write-Output "LAUNCHED $Target pid=$($proc.Id) hwnd=$hwnd (MCP port $port)"

        # An attached session that lands against an iconified window is the failure
        # mode described above Restore-WindowIfIconified: every read tool answers, but
        # input injection never drains and screenshots go stale. Rescue it here, before
        # the long discovery wait, so the session starts against a ticking editor.
        if (Restore-WindowIfIconified $hwnd) { Write-Output "Restored the editor window (it was minimized; injection cannot drain while iconified)." }

        # The window appears early, but MCP autostart runs at the END of editor init
        # (after project load: asset scan, quest DB, save games + the ~10-25s shader
        # warmup), so give the discovery file a generous window beyond -WaitSeconds.
        $discovery = Wait-Discovery $discoveryPath ([Math]::Max(120, $WaitSeconds))
        Write-Output "MCP discovery: $discoveryPath -> $($discovery.url)"

        # Re-check after the wait: the editor spends 10-25s in shader warmup here, and a
        # window minimized (by the user, or by whatever had foreground) during it would
        # leave the freshly attached session in exactly the state above.
        if (Restore-WindowIfIconified $hwnd) { Write-Output "Restored the editor window again after MCP startup (it had been minimized)." }
        if ($relayPath) {
            # An older attach from this worktree left a direct registration that is dead by now.
            if (Get-Command claude -ErrorAction SilentlyContinue) { & claude mcp remove "oloeditor-$port" 2>$null | Out-Null }
            $registered = Register-Relay $name $relayPath
            # No name: `stop` ends the editor and leaves the relay registered.
            Set-Content -Path $mcpFile -Value @('', $discoveryPath)
            if ($registered) {
                Write-Output "ATTACHED through the relay '$name' ($relayPath). It finds this editor and stays registered when it restarts; olo_relay_editors shows the state. A session started before the first registration needs one reconnect."
            }
            return
        }
        $registered = Register-Mcp $name $discovery.url $discovery.token
        Set-Content -Path $mcpFile -Value @($name, $discoveryPath)
        if ($registered) {
            Write-Output "ATTACHED MCP server '$name' at $($discovery.url). The olo_* tools are registered for Claude Code (a session reconnect may be needed to surface them). Use -Action stop to kill the editor and deregister."
        }
    }
    'stop' {
        if (-not $ProcId) {
            if (Test-Path $pidFile) { $ProcId = [int](Get-Content $pidFile | Select-Object -First 1) }
            else { throw "No -ProcId given and no $pidFile." }
        }
        Stop-Process -Id $ProcId -Force -ErrorAction SilentlyContinue
        Remove-Item $pidFile -ErrorAction SilentlyContinue
        Write-Output "Stopped pid $ProcId"

        # Tear down an MCP registration left by `attach` (best-effort).
        if (Test-Path $mcpFile) {
            $lines = @(Get-Content $mcpFile)
            $mcpName = $lines[0]
            $disc = if ($lines.Count -gt 1) { $lines[1] } else { $null }
            if ($mcpName -and (Get-Command claude -ErrorAction SilentlyContinue)) {
                & claude mcp remove $mcpName 2>$null | Out-Null
                Write-Output "Deregistered MCP server '$mcpName'"
            }
            if ($disc) { Remove-Item $disc -ErrorAction SilentlyContinue }
            Remove-Item $mcpFile -ErrorAction SilentlyContinue
        }
    }
}
