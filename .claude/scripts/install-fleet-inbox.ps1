<#
.SYNOPSIS
  Installs the orchestrator-to-worker inbox on this machine: the hook script, its Codex user hook
  and the olo-inbox plugin for the Antigravity CLI (agy). See docs/agent-rules/fleet-inbox.md.

.DESCRIPTION
  - Copies fleet_inbox_hook.py to %LOCALAPPDATA%\codex-runs\inbox_hook.py and creates inbox\.
  - Appends one PostToolUse entry to $CODEX_HOME\hooks.json (default ~\.codex) if no entry runs that
    exact command. It never reorders or edits existing entries: Codex keys trust on position and
    command, so the owner trusts a new entry once in interactive Codex (/hooks).
  - Writes the olo-inbox plugin to %LOCALAPPDATA%\codex-runs\agy-inbox-plugin and installs it with
    `agy plugin install` when agy is installed and the plugin is not.
  -Check changes nothing and exits 1 when a piece is missing.
#>
param([switch]$Check)
$ErrorActionPreference = 'Stop'

$runs = Join-Path $env:LOCALAPPDATA 'codex-runs'
$hookPath = Join-Path $runs 'inbox_hook.py'
$command = 'python "' + ($hookPath -replace '\\', '/') + '"'
$source = Join-Path $PSScriptRoot 'fleet_inbox_hook.py'
$codexHome = if ($env:CODEX_HOME) { $env:CODEX_HOME } else { Join-Path $HOME '.codex' }
$codexHooks = Join-Path $codexHome 'hooks.json'
$pluginDir = Join-Path $runs 'agy-inbox-plugin'
$missing = @()

function Find-Agy
{
    $cmd = Get-Command agy -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    foreach ($p in @((Join-Path $env:LOCALAPPDATA 'agy\bin\agy.exe'),
                     (Get-ChildItem (Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Packages\Google.AntigravityCLI_*\agy.exe') -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName)))
    {
        if ($p -and (Test-Path $p)) { return $p }
    }
    return $null
}

function Test-CodexEntry
{
    if (-not (Test-Path $codexHooks)) { return $false }
    $json = Get-Content $codexHooks -Raw | ConvertFrom-Json
    foreach ($group in @($json.hooks.PostToolUse)) {
        foreach ($h in @($group.hooks)) { if ($h.command -eq $command) { return $true } }
    }
    return $false
}

# 1. The hook script.
$scriptCurrent = (Test-Path $hookPath) -and ((Get-FileHash $hookPath).Hash -eq (Get-FileHash $source).Hash)
if (-not $scriptCurrent) {
    if ($Check) { $missing += "$hookPath is missing or differs from $source" }
    else {
        New-Item -ItemType Directory -Force (Join-Path $runs 'inbox') | Out-Null
        Copy-Item $source $hookPath -Force
        Write-Host "Installed $hookPath"
    }
}

# 2. The Codex user hook.
if (-not (Test-CodexEntry)) {
    if ($Check) { $missing += "no PostToolUse entry in $codexHooks runs: $command" }
    else {
        New-Item -ItemType Directory -Force $codexHome | Out-Null
        if (Test-Path $codexHooks) {
            Copy-Item $codexHooks "$codexHooks.bak-$(Get-Date -Format yyyyMMddHHmmss)"
            $json = Get-Content $codexHooks -Raw | ConvertFrom-Json
        } else {
            $json = [pscustomobject]@{ hooks = [pscustomobject]@{} }
        }
        if (-not $json.PSObject.Properties['hooks']) { $json | Add-Member hooks ([pscustomobject]@{}) }
        $entry = [pscustomobject]@{ matcher = '.*'; hooks = @([pscustomobject]@{ type = 'command'; command = $command; timeout = 10 }) }
        $groups = @()
        if ($json.hooks.PSObject.Properties['PostToolUse']) { $groups = @($json.hooks.PostToolUse) }
        $json.hooks | Add-Member -Force PostToolUse (@($groups) + $entry)
        $json | ConvertTo-Json -Depth 20 | Set-Content $codexHooks -Encoding utf8
        Write-Host "Added the inbox hook to $codexHooks. Trust it once: run codex interactively and accept it under /hooks."
    }
}

# 3. The agy plugin.
$agy = Find-Agy
if (-not $agy) {
    Write-Host 'agy is not installed: skipped the olo-inbox plugin (install Google.AntigravityCLI, then rerun).'
} else {
    $installed = (& $agy plugin list 2>$null | Out-String) -match '(?m)^- olo-inbox \(enabled'
    if (-not $installed) {
        if ($Check) { $missing += 'agy plugin olo-inbox is not installed and enabled' }
        else {
            New-Item -ItemType Directory -Force $pluginDir | Out-Null
            Copy-Item (Join-Path $PSScriptRoot 'fleet-inbox-agy-plugin\plugin.json') $pluginDir -Force
            $hooks = @{ 'olo-inbox' = @{ PreInvocation = @(@{ type = 'command'; command = $command; timeout = 10 }) } }
            $hooks | ConvertTo-Json -Depth 10 -Compress | Set-Content (Join-Path $pluginDir 'hooks.json') -Encoding utf8
            & $agy plugin install $pluginDir
            if ($LASTEXITCODE -ne 0) { throw "agy plugin install failed ($LASTEXITCODE)" }
        }
    }
}

if ($Check) {
    if ($missing.Count) { $missing | ForEach-Object { Write-Host "MISSING: $_" }; exit 1 }
    Write-Host 'Fleet inbox: hook script, Codex user hook and agy plugin are all in place.'
}
exit 0
