#requires -Version 7.0
<#
.SYNOPSIS
    Builds, packs and checks both KESTREL ZIPs from the checked-out commit, and puts them in one folder.
.DESCRIPTION
    ./scripts/steam/New-KestrelCandidate.ps1 -Destination D:/Presentations/Kestrel-CP2

    One command for a playtest build: configure, the Release editor and runtime through the build
    lock, the playtest ZIP (both backends) and the benchmark ZIP, their checks, then the copy. It
    stops at the first problem and copies nothing before every check has passed. It does not run the
    test suites; docs/ops/shipping.md says which and how.

    Everything runs without a window unless you ask for -HiddenDesktop. That adds the launcher, save
    and load, menu round trip and First Descent checks on Vulkan and OpenGL, windowed, on a desktop
    nobody sees. Claim the GPU first (docs/process/task-loop.md, 2c).
#>
param(
    # Must not hold a candidate of this commit yet.
    [Parameter(Mandatory)]
    [string]$Destination,

    # Packing and evidence: several GB. Default: build-cached/candidate-<commit>.
    [string]$WorkFolder,

    # The binaries are already built from this commit. The builders refuse them if they are not.
    [switch]$SkipBuild,

    [switch]$HiddenDesktop,

    # Passed to both builders: cook warnings known to be harmless.
    [string[]]$AcceptCookWarning = @()
)

$ErrorActionPreference = 'Stop'
Import-Module "$PSScriptRoot/KestrelPackage.psm1" -Force
$repo = (Resolve-Path "$PSScriptRoot/../..").Path
$commit = Get-KestrelCommit $repo
Assert-KestrelCheckout $repo
$target = [IO.Path]::GetFullPath($Destination)
$work = if ($WorkFolder) { [IO.Path]::GetFullPath($WorkFolder) } else { Join-Path $repo "build-cached/candidate-$commit" }
if (Test-Path -LiteralPath $work) { throw "$work exists. Remove it or name another -WorkFolder." }
if (Get-ChildItem -LiteralPath $target -Filter "KESTREL-*-$commit.zip" -ErrorAction SilentlyContinue) {
    throw "$target already holds a candidate of $commit."
}

function Invoke-Step([string]$Name, [scriptblock]$Command) {
    Write-Host "== $Name"
    $global:LASTEXITCODE = 0
    & $Command
    if ($LASTEXITCODE -ne 0) { throw "$Name failed with exit code $LASTEXITCODE." }
}

if (-not $SkipBuild) {
    # The build number is taken when CMake configures, so every candidate configures again.
    Invoke-Step 'Configure' { cmake --preset dev-cached -DOLO_GAME_PROJECT=KestrelProject }
    foreach ($name in @('OloRuntime', 'OloEditor')) {
        Invoke-Step "Build $name" {
            pwsh -NoProfile -File "$repo/.claude/skills/run-oloengine/build-lock.ps1" -Command `
                "cmake --build build-cached --target $name --config Release --parallel 6"
        }
    }
}

New-Item -ItemType Directory -Path $work | Out-Null
Write-Host '== Pack'
$playtest = & "$PSScriptRoot/Build-KestrelPlaytest.ps1" -OutputRoot "$work/playtest" -OwnerZip -IncludeVulkan -AcceptCookWarning $AcceptCookWarning |
    Select-Object -Last 1
$benchmark = & "$PSScriptRoot/Build-KestrelBenchmark.ps1" -OutputRoot "$work/benchmark" -AcceptCookWarning $AcceptCookWarning |
    Select-Object -Last 1

Invoke-Step 'Every texture is in the packs' {
    python "$PSScriptRoot/check_asset_pack.py" (@($playtest, $benchmark) |
        ForEach-Object { Join-Path (Split-Path -Parent $_) 'KESTREL/Assets/AssetPack.olopack' })
}
# In this process: the scripts also run under Windows PowerShell, whose own modules this
# session's module path would hide.
Write-Host '== Checks without a window'
& "$PSScriptRoot/Test-KestrelPlaytest.ps1" -PackagePath $playtest -EvidenceDirectory "$work/evidence/headless" `
    -ExpectedSha256 (Get-FileHash -LiteralPath $playtest).Hash
& "$PSScriptRoot/Test-KestrelBenchmark.ps1" -Archive $benchmark -EvidenceDirectory "$work/evidence/benchmark"

if ($HiddenDesktop) {
    foreach ($backend in @('Vulkan', 'OpenGL')) {
        foreach ($check in @('', '-SaveLoad', '-MenuRoundTrip', '-FirstDescent')) {
            $label = "$backend$check"
            $arguments = @('-NoProfile', '-File', "$PSScriptRoot/Test-KestrelPlaytest.ps1", '-PackagePath', $playtest,
                '-EvidenceDirectory', "$work/evidence/$label", '-Backend', $backend, '-Windowed')
            if ($check) { $arguments += $check }
            Invoke-Step "Hidden desktop: $label" {
                python "$PSScriptRoot/hidden_desktop.py" --report "$work/evidence/$label.json" --log "$work/evidence/$label.txt" `
                    --timeout 1500 -- pwsh @arguments
            }
        }
    }
}

New-Item -ItemType Directory -Path "$target/symbols-$commit" -Force | Out-Null
Copy-Item -LiteralPath $playtest, "$playtest.sha256", $benchmark -Destination $target
# Without the PDB of this exact executable nobody can read a crash from it.
Copy-Item -Path (Join-Path (Split-Path -Parent $playtest) 'symbols/*') -Destination "$target/symbols-$commit"
foreach ($zip in @($playtest, $benchmark)) {
    $copy = Join-Path $target (Split-Path -Leaf $zip)
    if ((Get-FileHash -LiteralPath $copy).Hash -ne (Get-FileHash -LiteralPath $zip).Hash) { throw "$copy differs from the checked ZIP." }
}
Write-Host "Candidate $commit is in $target. Evidence: $work/evidence."
if (-not $HiddenDesktop) { Write-Host 'Not checked on a graphics backend: run again with -HiddenDesktop, or by hand.' }
