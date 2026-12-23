#requires -Version 7.0
param(
    [Parameter(Mandatory)]
    [string]$OutputRoot,

    # CP1 is owner-local. Keep the Steam candidate workflow's default directory output.
    [switch]$OwnerZip,

    # The release runner has software GL only. Use both on a Vulkan-capable cook host.
    # An owner ZIP needs it: its README says how to start on Vulkan.
    [switch]$IncludeVulkan,

    # The checkout to build and pack, when it is not the one this script lies in: a frozen
    # checkpoint keeps its own code and still gets today's checks.
    [string]$Checkout,

    # Which checkpoint the owner ZIP is for: KESTREL-<checkpoint>-<commit>.zip.
    [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9.-]*$')]
    [string]$Checkpoint = 'CP1',

    # Regular expressions for cook warnings about missing content that are known to be harmless.
    [string[]]$AcceptCookWarning = @()
)

$ErrorActionPreference = 'Stop'
Import-Module "$PSScriptRoot/KestrelPackage.psm1" -Force
if ($OwnerZip -and -not $IncludeVulkan) {
    throw 'An owner ZIP ships both backends: pass -IncludeVulkan too, on a host with a Vulkan driver.'
}
$repo = (Resolve-Path -LiteralPath ($Checkout ? $Checkout : "$PSScriptRoot/../..")).Path
$editor = Join-Path $repo 'bin/Release/OloEditor/OloEditor.exe'
$runtime = Join-Path $repo 'bin/Release/OloRuntime/OloRuntime.exe'
foreach ($file in @($editor, $runtime)) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) {
        throw "Build OloEditor and OloRuntime in Release with OLO_GAME_PROJECT=KestrelProject first. Missing $file"
    }
}

$commit = Get-KestrelCommit $repo
Assert-KestrelCheckout $repo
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

Assert-KestrelCookLog $buildLog -Accept $AcceptCookWarning
Assert-KestrelScenes $package

$manifest = Get-Content -LiteralPath (Join-Path $package 'game.manifest') -Raw
$buildId = Assert-KestrelManifest $manifest $commit
Assert-KestrelRuntimeBuild -Executable (Join-Path $package 'KESTREL.exe') -WorkingDirectory "$repo/OloEditor" `
    -BuildId $buildId -Log (Join-Path $candidate 'runtime-self-check.log')
Save-KestrelSymbols -Runtime $runtime -Destination (Join-Path $candidate 'symbols') -BuildId $buildId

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

Assert-KestrelCheckout $repo -Commit $commit

if (-not $OwnerZip) {
    Write-Output $package
    return
}

if ($manifest -notmatch '(?m)^StartScene: Scenes/KestrelShell\.olo\s*$') {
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
Get-KestrelPlaytestReadme $buildId $commit | Set-Content -LiteralPath "$package/README.txt" -Encoding ascii

# Stream directly from the fresh cook, excluding the build log and any verification installs.
$zip = Join-Path $candidate "KESTREL-$Checkpoint-$commit.zip"
[IO.Compression.ZipFile]::CreateFromDirectory($package, $zip, [IO.Compression.CompressionLevel]::Optimal, $true)
$hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash
"$hash  $([IO.Path]::GetFileName($zip))" | Set-Content -LiteralPath "$zip.sha256" -Encoding ascii
Write-Host "Owner ZIP for $buildId ($commit), SHA256 $hash"
Write-Output $zip
