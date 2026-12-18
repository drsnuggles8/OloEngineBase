#requires -Version 5.1
param(
    [Parameter(Mandatory)]
    [string]$Archive,
    [Parameter(Mandatory)]
    [string]$EvidenceDirectory,
    [ValidateSet('Headless', 'OpenGL', 'Vulkan')]
    [string]$Backend = 'Headless'
)

$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath($EvidenceDirectory)
if (Test-Path -LiteralPath $root) { throw 'Use an empty, new evidence directory.' }
New-Item -ItemType Directory -Path $root | Out-Null
Add-Type -AssemblyName System.IO.Compression.FileSystem
$source = (Resolve-Path -LiteralPath $Archive).Path
(Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash | Set-Content -LiteralPath "$root/archive.sha256"
[IO.Compression.ZipFile]::ExtractToDirectory($source, "$root/extracted")
$package = "$root/extracted/KESTREL"
foreach ($file in @('README.txt', 'RunBenchmark.cmd', 'Kestrel.oloproj', 'Scenes/Scenes/KestrelStress.olo',
                    'Assets/Benchmarks/stress-guests.json', 'Assets/Benchmarks/stress-speeds.json',
                    'KESTREL-LICENSE.txt', 'OloEngine-LICENSE.txt', 'assets/shaders/Basic3D.glsl')) {
    if ((Get-Item -LiteralPath "$package/$file").Length -lt 1) { throw "Empty package file $file" }
}

& "$PSScriptRoot/Test-KestrelPlaytest.ps1" -PackagePath $package -EvidenceDirectory "$root/check" -Backend $Backend -Benchmark:($Backend -ne 'Headless')
