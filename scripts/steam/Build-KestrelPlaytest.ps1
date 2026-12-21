#requires -Version 7.0
param(
    [Parameter(Mandatory)]
    [string]$OutputRoot,

    # CP1 is owner-local. Keep the Steam candidate workflow's default directory output.
    [switch]$OwnerZip,

    # The release runner has software GL only. Use both on a Vulkan-capable cook host.
    [switch]$IncludeVulkan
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
# Bake from the same shader sources as this cook. Never stage the developer's
# shared cache, Vulkan driver blobs, diagnostics or stale programs. A GL program
# is only a hint, guarded by its exact driver stamp and the runtime link check.
$backends = @('opengl')
if ($IncludeVulkan) { $backends += 'vulkan' }
foreach ($backend in $backends) {
    $bake = [Diagnostics.ProcessStartInfo]::new()
    $bake.FileName = $editor
    $bake.WorkingDirectory = $start.WorkingDirectory
    $bake.UseShellExecute = $false
    $bake.CreateNoWindow = $true
    $bake.Environment['OLO_LOG_FILE'] = "$candidate/bake-$backend.log"
    $bake.Environment['OLO_SHADER_CACHE_DIR'] = "$candidate/bake"
    $bake.ArgumentList.Add('--bake-launch-shaders')
    $bake.ArgumentList.Add("--rhi=$backend")
    $process = [Diagnostics.Process]::Start($bake)
    try {
        $process.WaitForExit()
        if ($process.ExitCode -ne 0) { throw "Shader bake failed. See $candidate/bake-$backend.log" }
    } finally {
        $process.Dispose()
    }

    $destination = "$package/assets/LaunchShaders/$backend"
    New-Item -ItemType Directory -Path $destination -Force | Out-Null
    $stages = 0
    foreach ($file in Get-ChildItem -LiteralPath "$candidate/bake/$backend" -File) {
        if ($file.Name -match '\.cached_(opengl|vulkan12|vulkan14)\.(vert|frag|tesc|tese|mesh|task|comp)$') {
            $stages++
        } elseif ($backend -ne 'opengl' -or ($file.Name -notmatch '\.cached_opengl(?:\.bindless)?\.pgr$' -and
                  $file.Name -ne 'program_binary_driver_stamp.txt')) {
            continue
        }
        Copy-Item -LiteralPath $file.FullName -Destination $destination
    }
    if (!$stages) { throw "No $backend stages baked." }
    Write-Host "Staged $stages $backend shader stages."
}

if (-not $OwnerZip) {
    Write-Output $package
    return
}

$buildId = [regex]::Match($manifest, '(?m)^  BuildId: ([A-Za-z0-9.+-]+)\s*$').Groups[1].Value
if (-not $buildId -or $manifest -notmatch '(?m)^StartScene: Scenes/KestrelShell\.olo\s*$') {
    throw 'Expected a versioned KESTREL launcher manifest.'
}

# Check every app-local dependency, including any optional DLLs staged by this build.
$runtimeDirectory = Split-Path -Parent $runtime
foreach ($file in Get-ChildItem -LiteralPath $runtimeDirectory -File -Filter '*.dll') {
    if ($file.Length -eq 0 -or (Get-FileHash -LiteralPath $file.FullName).Hash -ne
        (Get-FileHash -LiteralPath (Join-Path $package $file.Name)).Hash) {
        throw "Packaged runtime dependency differs from Release: $($file.Name)"
    }
}

# The runtime mounts game.manifest and the pack. Include the project descriptor for provenance.
Copy-Item -LiteralPath "$repo/OloEditor/KestrelProject/Kestrel.oloproj" -Destination $package
Copy-Item -LiteralPath "$repo/OloEditor/KestrelProject/LICENSE" -Destination "$package/KESTREL-LICENSE.txt"
Copy-Item -LiteralPath "$repo/LICENSE" -Destination "$package/OloEngine-LICENSE.txt"
@"
KESTREL | First Descent
Windows x64, owner-local playtest
Build $buildId ($commit)

Extract the entire ZIP into a new folder at %USERPROFILE%\Games\FirstDescent.
Keep all files together. No build, download, installation or sign-in is needed.

Open PowerShell and run these two lines to set the working directory and launch.

Set-Location -LiteralPath "`$HOME\Games\FirstDescent\KESTREL"
.\KESTREL.exe

Choose Benchmark to measure the start view and the busiest view at 1920x1080.
When it finishes, choose Open folder to find the report, or paste this path
into File Explorer and look for the newest benchmark-*.json file.
%LOCALAPPDATA%\KESTREL\PlaytestReports

Credits and licence notices are available in the launcher and in Assets\Credits\Credits.yaml.
Please keep this build and your feedback private.
"@ | Set-Content -LiteralPath "$package/README.txt" -Encoding ascii

# Stream directly from the fresh cook, excluding the build log and any verification installs.
$zip = Join-Path $candidate "KESTREL-CP1-$commit.zip"
[IO.Compression.ZipFile]::CreateFromDirectory($package, $zip, [IO.Compression.CompressionLevel]::Optimal, $true)
$hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash
"$hash  $([IO.Path]::GetFileName($zip))" | Set-Content -LiteralPath "$zip.sha256" -Encoding ascii
Write-Host "Owner ZIP for $buildId ($commit), SHA256 $hash"
Write-Output $zip
