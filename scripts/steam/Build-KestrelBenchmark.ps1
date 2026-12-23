#requires -Version 7.0
param(
    [Parameter(Mandatory)]
    [string]$OutputRoot,

    # The checkout to build and pack, when it is not the one this script lies in: a frozen
    # checkpoint keeps its own code and still gets today's checks.
    [string]$Checkout,

    # Passed to Build-KestrelPlaytest.ps1.
    [string[]]$AcceptCookWarning = @()
)

$ErrorActionPreference = 'Stop'
Import-Module "$PSScriptRoot/KestrelPackage.psm1" -Force
$repo = (Resolve-Path -LiteralPath ($Checkout ? $Checkout : "$PSScriptRoot/../..")).Path
$package = & "$PSScriptRoot/Build-KestrelPlaytest.ps1" -OutputRoot $OutputRoot -Checkout $repo -AcceptCookWarning $AcceptCookWarning
$candidate = Split-Path -Parent $package
$commit = Get-KestrelCommit $repo
$buildId = Assert-KestrelManifest (Get-Content -LiteralPath (Join-Path $package 'game.manifest') -Raw) $commit
foreach ($file in @('Scenes/Scenes/KestrelStress.olo', 'Assets/Benchmarks/stress-guests.json',
                     'Assets/Benchmarks/stress-speeds.json', 'Assets/Terrain/SliceValley/SliceValley_Height.png',
                     'Assets/Models/Skier/LodenLOD0.gltf', 'Assets/Models/Lifts/DoubleChair/DoubleChairCarrier.gltf')) {
    if (-not (Test-Path -LiteralPath (Join-Path $package $file) -PathType Leaf)) {
        throw "The benchmark package is missing $file"
    }
}
Copy-Item -LiteralPath "$repo/OloEditor/KestrelProject/Kestrel.oloproj" -Destination $package
Copy-Item -LiteralPath "$PSScriptRoot/RunBenchmark.cmd" -Destination $package
Copy-Item -LiteralPath "$repo/OloEditor/KestrelProject/LICENSE" -Destination (Join-Path $package 'KESTREL-LICENSE.txt')
Copy-Item -LiteralPath "$repo/LICENSE" -Destination (Join-Path $package 'OloEngine-LICENSE.txt')
Get-KestrelBenchmarkReadme $buildId $commit | Set-Content -LiteralPath (Join-Path $package 'README.txt') -Encoding utf8
$zip = Join-Path $candidate "KESTREL-benchmark-$commit.zip"
[IO.Compression.ZipFile]::CreateFromDirectory($package, $zip, [IO.Compression.CompressionLevel]::Fastest, $true)
Write-Host "Offline package $zip"
Write-Output $zip
