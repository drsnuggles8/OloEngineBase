#requires -Version 7.0
param(
    [Parameter(Mandatory)]
    [string]$OutputRoot
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path "$PSScriptRoot/../..").Path
$package = & "$PSScriptRoot/Build-KestrelPlaytest.ps1" -OutputRoot $OutputRoot
$candidate = Split-Path -Parent $package
$commit = git -C $repo rev-parse --short=10 HEAD
if ($LASTEXITCODE -ne 0 -or $commit -notmatch '^[0-9a-f]{10,40}$') {
    throw 'Cannot identify benchmark revision.'
}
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
@"
KESTREL    /    Slice Valley
Extract the whole ZIP to a writable folder. Open a terminal there and run once

.\RunBenchmark.cmd

Leave the window open through shader preparation and both 300-frame passes.
The report labels the start view (KestrelStart) and busiest view (KestrelStress).
The benchmark sets a 1920x1080 window. Please leave it at that size.
The game checks Vulkan capabilities and uses OpenGL for comparison with the Radeon run.
The terminal prints the report path under %LOCALAPPDATA%\KESTREL\PlaytestReports.
The report contains device and driver information, build, scene, counts and timings.
Nothing is uploaded. Review the JSON before returning it privately if you choose.
If the run fails, keep OloEngine.log. No second run is needed.

Was it easy to follow congestion while zooming and find the report unaided?
See the launcher Credits and Assets/Credits/Credits.yaml for content attributions.
"@ | Set-Content -LiteralPath (Join-Path $package 'README.txt') -Encoding utf8
$zip = Join-Path $candidate "KESTREL-benchmark-$commit.zip"
[IO.Compression.ZipFile]::CreateFromDirectory($package, $zip, [IO.Compression.CompressionLevel]::Fastest, $true)
Write-Host "Offline package $zip"
Write-Output $zip
