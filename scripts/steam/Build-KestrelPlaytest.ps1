#requires -Version 7.0
param(
    [Parameter(Mandatory)]
    [string]$OutputRoot
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path "$PSScriptRoot/../..").Path
$editor = Join-Path $repo 'bin/Release/OloEditor/OloEditor.exe'
$runtime = Join-Path $repo 'bin/Release/OloRuntime/OloRuntime.exe'
foreach ($file in @($editor, $runtime)) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) {
        throw "Build OloEditor and OloRuntime in Release with OLO_GAME_PROJECT=KestrelProject first. Missing $file"
    }
}

$commit = git -C $repo rev-parse --short=10 HEAD
if ($LASTEXITCODE -ne 0 -or $commit -notmatch '^[0-9a-f]{10,40}$') {
    throw 'Could not identify the source commit.'
}
$candidate = Join-Path ([IO.Path]::GetFullPath($OutputRoot)) "kestrel-$commit"
$package = Join-Path $candidate 'KESTREL'
if (Test-Path -LiteralPath $candidate) {
    throw "Candidate already exists at $candidate. Choose a fresh output root."
}
New-Item -ItemType Directory -Path $candidate | Out-Null
$buildLog = Join-Path $candidate 'package-build.log'
$registry = Join-Path $repo 'OloEditor/KestrelProject/AssetRegistry.oar'
$registryBefore = (Get-FileHash -LiteralPath $registry).Hash

$start = [Diagnostics.ProcessStartInfo]::new()
$start.FileName = $editor
$start.WorkingDirectory = Join-Path $repo 'OloEditor'
$start.UseShellExecute = $false
$start.CreateNoWindow = $true
$start.EnvironmentVariables['OLO_LOG_FILE'] = $buildLog
foreach ($argument in @("--build-game=$candidate", '--project', 'KestrelProject/Kestrel.oloproj', '--scene', 'Scenes/KestrelShell.olo')) {
    $start.ArgumentList.Add($argument)
}

# The Windows-subsystem editor can return control to PowerShell while the cook is still running.
$process = [Diagnostics.Process]::Start($start)
try {
    $process.WaitForExit()
    if ($process.ExitCode -ne 0) {
        if (Test-Path -LiteralPath $buildLog) {
            Get-Content -LiteralPath $buildLog -Tail 30
        }
        throw "GameBuildPipeline exited with $($process.ExitCode) (see $buildLog)."
    }
} finally {
    $process.Dispose()
}

if ((Get-FileHash -LiteralPath $registry).Hash -ne $registryBefore) {
    throw 'The asset cooker changed the source registry.'
}

$manifest = Get-Content -LiteralPath (Join-Path $package 'game.manifest') -Raw
if ($manifest -notmatch "(?m)^\s+Commit: $commit\s*$" -or $manifest -notmatch '(?m)^GameModule: Kestrel\s*$') {
    throw 'The packaged manifest does not describe this checkout and the Kestrel native module.'
}

$credits = 'Assets/Credits/Credits.yaml'
$sourceCredits = Join-Path "$repo/OloEditor/KestrelProject" $credits
$stagedCredits = Join-Path $package $credits
# The credits carry licence notices, so a candidate without them is refused.
foreach ($file in @($sourceCredits, $stagedCredits)) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) {
        throw "Missing credits file: $file"
    }
}
if ((Get-FileHash -LiteralPath $sourceCredits).Hash -ne (Get-FileHash -LiteralPath $stagedCredits).Hash) {
    throw 'Packaged credits differ from the project source.'
}
Write-Output $package
