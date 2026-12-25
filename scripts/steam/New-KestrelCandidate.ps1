#requires -Version 7.0
<#
.SYNOPSIS
    Builds, packs and checks both KESTREL ZIPs from the checked-out commit, and puts them where the owner plays.
.DESCRIPTION
    ./scripts/steam/New-KestrelCandidate.ps1 -Checkpoint CP2

    The result is D:/Playtest/KESTREL-CP2-<date>/: both ZIPs, the playtest unpacked in Playtest/,
    READ-ME-FIRST.md and the symbols.

    One command for a playtest build: configure, the Release editor and runtime through the build
    lock, the playtest ZIP (both backends) and the benchmark ZIP, their checks, then the copy. It
    stops at the first problem and copies nothing before every check has passed. It does not run the
    test suites; docs/ops/shipping.md says which and how.

    Everything runs without a window unless you ask for -HiddenDesktop. That adds the launcher, save
    and load, menu round trip and First Descent checks on Vulkan and OpenGL, windowed, on a desktop
    nobody sees. Claim the GPU first (docs/process/task-loop.md, 2c).
#>
param(
    [Parameter(Mandatory)]
    [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9.-]*$')]
    [string]$Checkpoint,

    # A new or empty folder. Default: D:/Playtest/KESTREL-<checkpoint>-<date>.
    [string]$Destination,

    # The owner's page. Without one the script writes the parts that never change and marks what
    # you have to write.
    [string]$Page,

    # The checkout to build and pack, when it is not the one this script lies in: a frozen
    # checkpoint keeps its own code and still gets today's checks.
    [string]$Checkout,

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
$repo = (Resolve-Path -LiteralPath ($Checkout ? $Checkout : "$PSScriptRoot/../..")).Path
$commit = Get-KestrelCommit $repo
Assert-KestrelCheckout $repo
Write-KestrelBranchWarning $repo $commit
if (-not $Destination) { $Destination = "D:/Playtest/KESTREL-$Checkpoint-$(Get-Date -Format yyyy-MM-dd)" }
$target = [IO.Path]::GetFullPath($Destination)
Assert-KestrelNewFolder $target
$pageText = if ($Page) { Get-Content -LiteralPath $Page -Raw }
$work = if ($WorkFolder) { [IO.Path]::GetFullPath($WorkFolder) } else { Join-Path $repo "build-cached/candidate-$commit" }
if (Test-Path -LiteralPath $work) { throw "$work exists. Remove it or name another -WorkFolder." }

function Invoke-Step([string]$Name, [scriptblock]$Command) {
    Write-Host "== $Name"
    $global:LASTEXITCODE = 0
    & $Command
    if ($LASTEXITCODE -ne 0) { throw "$Name failed with exit code $LASTEXITCODE." }
}

# The checks need it after the build and the cook; without it that hour would be lost.
Invoke-Step 'Find Python' { python --version }

if (-not $SkipBuild) {
    # The build number is taken when CMake configures, so every candidate configures again.
    Push-Location -LiteralPath $repo
    try {
        # Every option by name: a build folder keeps what it was configured with before.
        Invoke-Step 'Configure' {
            cmake --preset dev-cached -DOLO_GAME_PROJECT=KestrelProject -DOLO_WITH_CSHARP=ON -DOLO_WITH_STEAM=OFF `
                -DKESTREL_PLAYTEST_BUILD=ON
        }
        # Not $name: Invoke-Step's own $Name would hide it inside the block.
        foreach ($binary in @('OloRuntime', 'OloEditor')) {
            Invoke-Step "Build $binary" {
                pwsh -NoProfile -File "$repo/.claude/skills/run-oloengine/build-lock.ps1" -Command `
                    "cmake --build build-cached --target $binary --config Release --parallel 6" |
                    Tee-Object -Variable said
                # It then ends with 0 and has built nothing: the older binary may have other options.
                if ($said -match '^\[build-lock\] superseded') {
                    throw "$binary was not built: this folder queued the same build again. Run one candidate at a time."
                }
            }
        }
    } finally {
        Pop-Location
    }
}

# The builders take the commit they find. It has to be the one named above, before and after packing.
Assert-KestrelCheckout $repo -Commit $commit
New-Item -ItemType Directory -Path $work | Out-Null
Write-Host '== Pack'
$playtest = & "$PSScriptRoot/Build-KestrelPlaytest.ps1" -OutputRoot "$work/playtest" -Checkout $repo -OwnerZip -IncludeVulkan -Checkpoint $Checkpoint `
    -AcceptCookWarning $AcceptCookWarning |
    Select-Object -Last 1
$benchmark = & "$PSScriptRoot/Build-KestrelBenchmark.ps1" -OutputRoot "$work/benchmark" -Checkout $repo -AcceptCookWarning $AcceptCookWarning |
    Select-Object -Last 1

foreach ($zip in @($playtest, $benchmark)) {
    $manifest = Join-Path (Split-Path -Parent $zip) 'KESTREL/game.manifest'
    Assert-KestrelManifest (Get-Content -LiteralPath $manifest -Raw) $commit | Out-Null
}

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

if (-not $pageText) {
    $pageText = Get-KestrelOwnerPage -Checkpoint $Checkpoint -Commit $commit -Date (Get-Date) `
        -Playtest (Split-Path -Leaf $playtest) -Benchmark (Split-Path -Leaf $benchmark)
}
$gaps = Publish-KestrelCandidate -Target $target -Playtest $playtest -Benchmark $benchmark -Page $pageText `
    -Symbols (Join-Path (Split-Path -Parent $playtest) 'symbols')
Write-Host "Candidate $commit is in $target. Evidence: $work/evidence."
# Again: the first one is an hour of output further up.
Write-KestrelBranchWarning $repo $commit
if ($gaps) { Write-Warning "$target/READ-ME-FIRST.md still says TO WRITE. Finish it before the owner reads it." }
if (-not $HiddenDesktop) { Write-Host 'Not checked on a graphics backend: run again with -HiddenDesktop, or by hand.' }
