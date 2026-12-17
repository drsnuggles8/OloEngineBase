#requires -Version 5.1
param(
    [Parameter(Mandatory)]
    [string]$PackagePath,

    [Parameter(Mandatory)]
    [string]$EvidenceDirectory,

    [ValidateSet('Headless', 'OpenGL', 'Vulkan')]
    [string]$Backend = 'Headless',

    [switch]$Benchmark,

    [string]$SoftwareOpenGLDirectory,

    [switch]$FirstDescent,

    [ValidatePattern('^[0-9a-fA-F]{64}$')]
    [string]$ExpectedSha256
)

$ErrorActionPreference = 'Stop'
$source = (Resolve-Path -LiteralPath $PackagePath).Path
$archive = (Test-Path -LiteralPath $source -PathType Leaf) -and [IO.Path]::GetExtension($source) -eq '.zip'
if ($ExpectedSha256 -and -not $archive) {
    throw 'ExpectedSha256 applies only to a ZIP.'
}
$evidence = [IO.Path]::GetFullPath($EvidenceDirectory)
if ($evidence.TrimEnd('\', '/') -eq $source -or $evidence.StartsWith("$source\", [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Keep verification evidence outside the candidate directory.'
}
if ($Benchmark -and $Backend -eq 'Headless') {
    throw 'The benchmark needs a graphics backend.'
}
if ($FirstDescent -and ($Backend -eq 'Headless' -or $Benchmark)) {
    throw 'FirstDescent needs a graphics backend and runs separately from the benchmark.'
}
if ($SoftwareOpenGLDirectory -and $Backend -ne 'OpenGL') {
    throw 'SoftwareOpenGLDirectory applies only to the OpenGL check.'
}
$isolated = Join-Path $evidence 'install'
if (Test-Path -LiteralPath $isolated) {
    throw "Select a fresh evidence directory. An install already exists at $isolated."
}
New-Item -ItemType Directory -Force -Path $evidence | Out-Null
if ($archive) {
    $hash = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash
    if ($ExpectedSha256 -and $hash -ne $ExpectedSha256) {
        throw "The ZIP checksum differs from the expected SHA256. Received $hash."
    }
    "$hash  $([IO.Path]::GetFileName($source))" | Set-Content -LiteralPath "$evidence/archive.sha256" -Encoding ascii
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::ExtractToDirectory($source, $isolated)
    $isolated = Join-Path $isolated 'KESTREL'
} else {
    Copy-Item -LiteralPath $source -Destination $isolated -Recurse
}
if ($SoftwareOpenGLDirectory) {
    # Stays in this install copy. The clean-container check uses the exact candidate.
    Copy-Item -LiteralPath (Join-Path $SoftwareOpenGLDirectory 'opengl32.dll') -Destination $isolated
    $wgl = Join-Path $SoftwareOpenGLDirectory 'libgallium_wgl.dll'
    if (Test-Path -LiteralPath $wgl -PathType Leaf) {
        Copy-Item -LiteralPath $wgl -Destination $isolated
    }
}

$required = @(
    'KESTREL.exe', 'game.manifest', 'Assets/AssetPack.olopack',
    'Scenes/Scenes/KestrelShell.olo', 'Scenes/Scenes/KestrelStart.olo', 'Scenes/Scenes/KestrelStress.olo', 'Assets/Credits/Credits.yaml',
    'Resources/Scripts/OloEngine-ScriptCore.dll', 'Resources/Scripts/Kestrel-Scripting.dll',
    'mono/lib/mono/4.5/mscorlib.dll', 'msvcp140.dll', 'vcruntime140.dll',
    'shaderc_shared.dll', 'shaderc_shared.dll.LICENSE.txt', 'assets/shaders/Basic3D.glsl'
)
if ($archive) {
    $required += @('README.txt', 'Kestrel.oloproj', 'KESTREL-LICENSE.txt', 'OloEngine-LICENSE.txt')
}
foreach ($file in $required) {
    $path = Join-Path $isolated $file
    if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or (Get-Item -LiteralPath $path).Length -eq 0) {
        throw "Missing or empty package file: $file"
    }
}

$manifest = Get-Content -LiteralPath (Join-Path $isolated 'game.manifest') -Raw
$buildId = [regex]::Match($manifest, '(?m)^  BuildId: ([A-Za-z0-9.+-]+)\s*$').Groups[1].Value
$commit = [regex]::Match($manifest, '(?m)^  Commit: ([0-9a-f]{10,40})\s*$').Groups[1].Value
if (-not $buildId -or -not $commit -or $manifest -notmatch '(?m)^StartScene: Scenes/KestrelShell\.olo\s*$' -or
    $manifest -notmatch '(?m)^GameModule: Kestrel\s*$' -or
    $manifest -notmatch '(?m)^ScriptAssembly: Kestrel-Scripting\.dll\s*$') {
    throw 'Expected a versioned KESTREL launcher manifest.'
}

$profile = Join-Path $evidence 'profile'
foreach ($subdir in @('Local', 'Roaming', 'Temp')) {
    New-Item -ItemType Directory -Path (Join-Path $profile $subdir) | Out-Null
}

$start = New-Object Diagnostics.ProcessStartInfo
$mapBenchmarkShare = $false
$start.FileName = Join-Path $isolated 'KESTREL.exe'
$start.WorkingDirectory = $isolated
$start.UseShellExecute = $false
$start.CreateNoWindow = $true
$start.EnvironmentVariables.Clear()
$start.EnvironmentVariables['SystemRoot'] = $env:SystemRoot
$start.EnvironmentVariables['WINDIR'] = $env:SystemRoot
$start.EnvironmentVariables['PATH'] = "$env:SystemRoot\System32;$env:SystemRoot"
$start.EnvironmentVariables['USERPROFILE'] = $profile
$start.EnvironmentVariables['LOCALAPPDATA'] = Join-Path $profile 'Local'
$start.EnvironmentVariables['APPDATA'] = Join-Path $profile 'Roaming'
$start.EnvironmentVariables['TEMP'] = Join-Path $profile 'Temp'
$start.EnvironmentVariables['TMP'] = $start.EnvironmentVariables['TEMP']
if ($SoftwareOpenGLDirectory) {
    # Mesa's Windows WGL build also offers D3D12. Force the software driver.
    $start.EnvironmentVariables['GALLIUM_DRIVER'] = 'llvmpipe'
}
$marker = '[Runtime] Package verified: KestrelShell.olo'
if ($Backend -eq 'Headless') {
    $start.Arguments = '--verify-package'
} elseif ($FirstDescent) {
    $start.Arguments = "--rhi=$($Backend.ToLowerInvariant()) --playtest-cp1"
    $marker = '[Playtest] First Descent rendered and exiting'
} elseif ($Benchmark) {
    if ($Backend -eq 'OpenGL' -and (Test-Path -LiteralPath "$isolated/RunBenchmark.cmd")) {
        # With /cmd.exe in the shell path, cmd interprets /c and creates a directory named .exe.
        $start.FileName = Join-Path $env:SystemRoot 'System32\cmd.exe'
        $mapBenchmarkShare = $isolated.StartsWith('\\')
        $start.Arguments = '/d /e:on /v:off /c .\RunBenchmark.cmd'
        $start.EnvironmentVariables['PATH'] += ";$env:SystemRoot\System32\WindowsPowerShell\v1.0"
    } else {
        $start.Arguments = "--rhi=$($Backend.ToLowerInvariant()) --playtest-benchmark"
    }
    $marker = '[Playtest] Start view complete, opening KestrelStress'
} else {
    # The smoke opens on the Credits page, so the shipped licence notices are drawn.
    $start.Arguments = "--rhi=$($Backend.ToLowerInvariant()) --playtest-smoke --playtest-credits"
    $marker = '[Playtest] Launcher rendered and exiting'
}

$process = $null
$mappedDrive = $null
try {
    if ($mapBenchmarkShare) {
        # cmd cannot start in a UNC directory. Own the temporary drive here so a timeout
        # that kills cmd before its popd cannot strand the mapping.
        $network = New-Object -ComObject WScript.Network
        $used = [Environment]::GetLogicalDrives()
        foreach ($letter in ([int][char]'Z')..([int][char]'D')) {
            $drive = "$([char]$letter):"
            if ("$drive\" -in $used) { continue }
            try {
                $network.MapNetworkDrive($drive, $isolated, $false)
            } catch {
                # A concurrent or remembered mapping can reserve a letter absent from GetLogicalDrives.
                $mappingError = $_.Exception.GetBaseException().HResult -band 0xffff
                if ($mappingError -in 85, 1202) { continue }
                throw
            }
            $mappedDrive = $drive
            $start.WorkingDirectory = "$drive\"
            break
        }
        if (!$mappedDrive) { throw "No free drive letter for $isolated." }
    }
    $process = [Diagnostics.Process]::Start($start)
    # The cold shader cache builds before the bounded tour.
    $timeoutMs = if ($Benchmark) { 900000 } else { 360000 }
    if (-not $process.WaitForExit($timeoutMs)) {
        # Windows PowerShell 5.1 lacks Kill(true). The OpenGL launcher
        # waits in cmd.exe with KESTREL.exe running underneath it.
        & "$env:SystemRoot\System32\taskkill.exe" /PID $process.Id /T /F
        if ($LASTEXITCODE -ne 0 -or -not $process.WaitForExit(10000)) {
            throw "Timed out and could not confirm process tree termination for PID $($process.Id)."
        }
        throw 'The packaged runtime timed out.'
    }
    if ($process.ExitCode -ne 0) {
        throw "The packaged runtime exited with $($process.ExitCode)."
    }
} finally {
    if ($process) { $process.Dispose() }
    try {
        $log = Join-Path $isolated 'OloEngine.log'
        if (Test-Path -LiteralPath $log -PathType Leaf) {
            Copy-Item -LiteralPath $log -Destination (Join-Path $evidence 'launch.log')
        }
    } finally {
        if ($mappedDrive) {
            try {
                $network.RemoveNetworkDrive($mappedDrive, $false, $false)
            } catch {
                Write-Warning "Could not release benchmark drive $mappedDrive for $isolated. $_"
            }
        }
    }
}

$logText = Get-Content -LiteralPath (Join-Path $evidence 'launch.log') -Raw -Encoding UTF8
$appName = if ($Backend -eq 'Headless') { 'OloEngine Game' } else { 'KESTREL' }
$appBuild = [regex]::Match($logText, "\[$([regex]::Escape($appName))\] Build: (?<id>[^\r\n]+)")
if (-not $appBuild.Success -or $appBuild.Groups['id'].Value -cne $buildId) {
    throw "Executable build '$($appBuild.Groups['id'].Value)' differs from the manifest build '$buildId'."
}
foreach ($expected in @(
    $marker, "[Runtime] Build: $buildId",
    "[Runtime] Commit: $commit", '[Runtime] Asset pack loaded successfully'
)) {
    if (-not $logText.Contains($expected)) {
        throw "Missing launch assertion: $expected"
    }
}

$fingerprint = 'not loaded'
if ($Backend -ne 'Headless') {
    if (-not $logText.Contains('KESTREL startup script ran.')) {
        throw 'The launcher did not execute its packaged C# script.'
    }
    # The running world's content fingerprint must reach the log, the launcher and the report (#1846).
    # Headless verification opens no world, so no content is loaded there.
    $content = [regex]::Match($logText, "\[GameContent\] 'Kestrel': \d+ definitions from \d+ file\(s\), fingerprint (?<fp>[^\s]+)")
    if (-not $content.Success) {
        throw 'The packaged runtime did not log the KESTREL content fingerprint.'
    }
    $fingerprint = $content.Groups['fp'].Value
    if (-not $Benchmark -and -not $FirstDescent) {
        $creditsFile = Join-Path $isolated 'Assets/Credits/Credits.yaml'
        # Only Attributions are shown. Assets also has Notice keys (licence file paths).
        $credits = Get-Content -LiteralPath $creditsFile -Raw
        $attributions = [regex]::Match($credits, '(?ms)^Attributions:.*?(?=^\w|\z)').Value
        $entries = [regex]::Matches($attributions, '(?m)^[ \t]+(?:-[ \t]+)?Notice:').Count
        if ($entries -lt 1 -or -not $logText.Contains("[Playtest] Loaded $entries credit entries") -or
            -not $logText.Contains("[Playtest] Credits page shows $entries entries, all visible")) {
            throw "The Credits page did not show all $entries packaged credit entries without scrolling."
        }
    }
    if (-not $logText.Contains("[Playtest] Content fingerprint: $fingerprint")) {
        throw "The launcher did not show the content fingerprint $fingerprint."
    }
    $reports = Join-Path $profile 'Local/KESTREL/PlaytestReports'
    $modes = @('session')
    if ($Benchmark) {
        $modes = @('benchmark')
        if (@(Get-ChildItem -LiteralPath $reports -Filter '*.json').Count -ne 1 -or
            -not $logText.Contains('[Playtest] Capability check complete')) {
            throw 'The benchmark must check capability and write exactly one report.'
        }
    }
    foreach ($mode in $modes) {
        $files = @(Get-ChildItem -LiteralPath $reports -Filter "$mode-*.json")
        if ($files.Count -ne 1) { throw "Expected one $mode report." }
        $report = Get-Content -LiteralPath $files[0].FullName -Raw | ConvertFrom-Json
        if (-not $logText.Contains("[Playtest] Wrote $($files[0].FullName)")) {
            throw "Missing absolute path for the $mode report."
        }
        $fields = @(
            'schemaVersion', 'mode', 'buildId', 'commit', 'contentFingerprint', 'gpu', 'driver',
            'backend', 'preset', 'renderingPath', 'resolution', 'peakProcessLifetimeRamBytes'
        )
        $measurements = @('benchmarkScene', 'elapsedSeconds', 'frameCount', 'frameTimeMs',
                          'peakTrackedVramBytes', 'population', 'simulationSpeed')
        $schema = 1
        $views = @($report)
        if ($Benchmark) {
            $fields += @('capability', 'startView', 'busiestView')
            $schema = 3
            $busy = $report.busiestView
            $views = @($report.startView, $busy)
            if ($report.startView.benchmarkScene -cne 'KestrelStart' -or $busy.benchmarkScene -cne 'KestrelStress' -or
                $report.resolution.width -ne 1920 -or $report.resolution.height -ne 1080 -or
                $busy.population -lt 20000 -or $busy.work.submittedToCrowd -lt 20000 -or
                $busy.work.camera -ne 'tour' -or $busy.work.seed -ne 42 -or $busy.work.arm -ne 'Full' -or
                $busy.simulationSpeed -ne 1 -or $busy.work.simulationCpuMs -le 0 -or
                $report.capability -notmatch 'Vulkan capability report|ADR 0010') {
                throw 'Missing start view, KestrelStress workload or device report.'
            }
            if ((Compare-Object $measurements @($report.startView.PSObject.Properties.Name)) -or
                (Compare-Object ($measurements + 'work') @($busy.PSObject.Properties.Name))) {
                throw 'Unexpected benchmark view fields.'
            }
        } else {
            $fields += $measurements
        }
        if (Compare-Object $fields @($report.PSObject.Properties.Name)) {
            throw "Unexpected fields in the $mode report."
        }
        if ($report.schemaVersion -ne $schema -or $report.mode -ne $mode -or $report.buildId -ne $buildId -or
            $report.commit -ne $commit -or $report.contentFingerprint -cne $fingerprint -or
            $report.backend -ne $Backend -or $report.resolution.width -lt 1 -or $report.resolution.height -lt 1) {
            throw "The $mode report did not match the launched build."
        }
        foreach ($view in $views) {
            if ($view.frameCount -lt 1 -or ($Benchmark -and $view.frameCount -ne 300) -or
                $view.frameTimeMs.p50 -le 0 -or $view.frameTimeMs.p95 -lt $view.frameTimeMs.p50 -or
                $view.frameTimeMs.p99 -lt $view.frameTimeMs.p95 -or $view.elapsedSeconds -le 0) {
                throw "Invalid frame samples in the $mode report for $($view.benchmarkScene)."
            }
        }
        if ($SoftwareOpenGLDirectory -and $report.gpu -notmatch '^llvmpipe\b') {
            throw "The $mode report did not identify Mesa's llvmpipe software renderer."
        }
        Copy-Item -LiteralPath $files[0].FullName -Destination (Join-Path $evidence "$mode.json")
    }
}

Write-Host "Verified KESTREL $buildId ($commit), content $fingerprint, $Backend, exit 0. Evidence in $evidence."
