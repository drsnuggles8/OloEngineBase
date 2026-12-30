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

    # Main menu -> new game -> pause -> main menu, four times (#1759).
    [switch]$MenuRoundTrip,

    # Settings change, save, read back on relaunch, and a corrupt file's loud fallback (#1759).
    [switch]$Settings,

    # New game, quick save and quit; relaunch, Continue, and the same world (#1759).
    [switch]$SaveLoad,

    # Every start windowed at 1600x900 and silent, for a hidden desktop on a PC in use
    # (hidden_desktop.py). Settings and Benchmark change the window or vertical sync themselves.
    [switch]$Windowed,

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
$menuChecks = @($MenuRoundTrip, $Settings, $SaveLoad) | Where-Object { $_ }
if ($menuChecks.Count -gt 0 -and ($Backend -eq 'Headless' -or $Benchmark -or $FirstDescent -or $menuChecks.Count -gt 1)) {
    throw 'MenuRoundTrip, Settings and SaveLoad each need a graphics backend and run on their own.'
}
if ($Windowed -and ($Backend -eq 'Headless' -or $Benchmark -or $Settings)) {
    throw 'Windowed needs a graphics backend and does not go with Settings or Benchmark.'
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
    'Scenes/Scenes/KestrelShell.olo', 'Scenes/Scenes/KestrelStart.olo', 'Scenes/Scenes/KestrelStress.olo', 'Assets/Audio/ResortSound.yaml', 'Assets/Credits/Credits.yaml',
    'Resources/Scripts/OloEngine-ScriptCore.dll', 'Resources/Scripts/Kestrel-Scripting.dll',
    'mono/lib/mono/4.5/mscorlib.dll', 'msvcp140.dll', 'vcruntime140.dll',
    'shaderc_shared.dll', 'shaderc_shared.dll.LICENSE.txt', 'assets/shaders/Basic3D.glsl'
)
if ($archive) {
    $required += @('README.txt', 'Kestrel.oloproj', 'KESTREL-LICENSE.txt', 'OloEngine-LICENSE.txt')
    # An owner ZIP ships both backends' shaders and says how to start each one.
    foreach ($api in @('opengl', 'vulkan')) {
        $stages = @(Get-ChildItem -LiteralPath "$isolated/assets/LaunchShaders/$api" -File -ErrorAction SilentlyContinue |
            Where-Object { $_.Length -gt 0 -and $_.Name -match "\.cached_$api" })
        if ($stages.Count -eq 0) { throw "The owner ZIP has no $api launch shaders." }
    }
    if ((Get-Content -LiteralPath "$isolated/README.txt" -Raw) -notmatch 'KESTREL\.exe --rhi=vulkan') {
        throw 'The README does not say how to start on Vulkan.'
    }
}
# The `Clip` of every bed, as the game's YAML reader takes it. PowerShell has no such reader, so this walks
# through the text: a quoted value may hold any character, a plain one ends at a comment and, inside braces,
# at a comma or a brace. YAML that the bed file does not use (anchors, tags, values over several lines) stops
# the check instead of giving a wrong name.
function Get-BedClips([string]$Text) {
    $clips = @()
    $names = 0
    $key = $null
    $depth = 0
    $at = 0
    while ($at -lt $Text.Length) {
        $end = if ($depth -gt 0) { '\r\n,{}\[\]' } else { '\r\n' }
        $token = [regex]::new('\G(?:\s+|(?<=^|\s)#[^\r\n]*|---(?=\s|\z)|(?<mark>[{}\[\],]|-(?=\s|\z))' +
            '|"(?<double>(?:[^"\\\r\n]|\\[\\"/])*)"|''(?<single>(?:[^''\r\n]|'''')*)''' +
            '|(?<plain>[^\s,{}\[\]"''|>&*!%@`#' + "$end][^$end]*?(?=\s+#|[ \t]*:(?:\s|\z)|\s*(?:[$end]|\z))))").Match($Text, $at)
        if (-not $token.Success) { throw "Assets/Audio/ResortSound.yaml: this check cannot read it from character $at on." }
        $at += $token.Length
        if ($token.Groups['mark'].Success) {
            if ($token.Value -in '{', '[') { ++$depth }
            if ($token.Value -in '}', ']') { --$depth }
            if ($depth -lt 0 -or ($key -cin 'Clip', 'Name' -and $token.Value -in '{', '[', '-')) {
                throw "Assets/Audio/ResortSound.yaml: this check did not expect $token before character $at."
            }
            $key = $null
            continue
        }
        $quoted = $token.Groups['double'].Success -or $token.Groups['single'].Success
        if (-not $quoted -and -not $token.Groups['plain'].Success) { continue }
        $value = if ($token.Groups['double'].Success) { $token.Groups['double'].Value -replace '\\(.)', '$1' }
        elseif ($token.Groups['single'].Success) { $token.Groups['single'].Value.Replace("''", "'") }
        else { $token.Value }
        $colon = [regex]::new($(if ($quoted -and $depth -gt 0) { '\G[ \t]*:' } else { '\G[ \t]*:(?=\s|\z)' })).Match($Text, $at)
        if ($colon.Success) {
            $key = $value
            $at += $colon.Length
            continue
        }
        if ($null -eq $key) { throw "Assets/Audio/ResortSound.yaml: this check does not know what '$value' belongs to." }
        if ($key -ceq 'Clip') { $clips += $value }
        if ($key -ceq 'Name') { ++$names }
        $key = $null
    }
    if ($depth -ne 0 -or $clips.Count -eq 0 -or $clips.Count -ne $names) {
        throw "Assets/Audio/ResortSound.yaml names $($clips.Count) clips, not one for every bed."
    }
    return $clips
}
$bedFile = Join-Path $isolated 'Assets/Audio/ResortSound.yaml'
if (Test-Path -LiteralPath $bedFile -PathType Leaf) {
    # Any clip can be replaced by a recording, so none is named here.
    $required += Get-BedClips (Get-Content -LiteralPath $bedFile -Raw -Encoding UTF8) | ForEach-Object { "Assets/$_" }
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

if ($Windowed) {
    New-Item -ItemType Directory -Path (Join-Path $profile 'Local/KESTREL') | Out-Null
    @('UserSettings:', '  SchemaVersion: 1', '  Display:', '    Mode: Windowed', '    Width: 1600', '    Height: 900',
      '  Audio:', '    MasterVolume: 0') |
        Set-Content -LiteralPath (Join-Path $profile 'Local/KESTREL/Settings.yaml') -Encoding ascii
}

# One launch of the isolated install, with this script's clean profile. Every launch shares the
# profile, so a later launch sees what an earlier one saved (the -Settings check relies on it).
# -BenchmarkCmd starts the package's RunBenchmark.cmd through cmd.exe instead of KESTREL.exe.
function Invoke-Kestrel([string]$Arguments, [string]$Label, [switch]$BenchmarkCmd) {
    $start = New-Object Diagnostics.ProcessStartInfo
    $start.FileName = Join-Path $isolated 'KESTREL.exe'
    $start.WorkingDirectory = $isolated
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.EnvironmentVariables.Clear()
    $start.EnvironmentVariables['SystemRoot'] = $env:SystemRoot
    $start.EnvironmentVariables['WINDIR'] = $env:SystemRoot
    $start.EnvironmentVariables['OLO_AUDIO_SILENT'] = '1' # an automated run is never heard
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
    $start.Arguments = if ($Windowed) { "$Arguments --windowed" } else { $Arguments }
    $mapBenchmarkShare = $false
    if ($BenchmarkCmd) {
        # With /cmd.exe in the shell path, cmd interprets /c and creates a directory named .exe.
        $start.FileName = Join-Path $env:SystemRoot 'System32\cmd.exe'
        $mapBenchmarkShare = $isolated.StartsWith('\\')
        $start.Arguments = '/d /e:on /v:off /c .\RunBenchmark.cmd /nopause'
        $start.EnvironmentVariables['PATH'] += ";$env:SystemRoot\System32\WindowsPowerShell\v1.0"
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
                throw "Timed out and could not confirm process tree termination for PID $($process.Id) ($Label)."
            }
            throw "The packaged runtime timed out ($Label)."
        }
        if ($process.ExitCode -ne 0) {
            throw "The packaged runtime exited with $($process.ExitCode) ($Label)."
        }
    } finally {
        if ($process) { $process.Dispose() }
        try {
            $log = Join-Path $isolated 'OloEngine.log'
            if (Test-Path -LiteralPath $log -PathType Leaf) {
                Copy-Item -LiteralPath $log -Destination (Join-Path $evidence "$Label.log")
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
    return Get-Content -LiteralPath (Join-Path $evidence "$Label.log") -Raw -Encoding UTF8
}

$rhi = "--rhi=$($Backend.ToLowerInvariant())"
$marker = '[Runtime] Package verified: KestrelShell.olo'
$benchmarkCmd = $false
if ($Backend -eq 'Headless') {
    $arguments = '--verify-package'
} elseif ($FirstDescent) {
    $arguments = "$rhi --playtest-cp1"
    $marker = '[Playtest] First Descent rendered and exiting'
} elseif ($Benchmark) {
    # The OpenGL package starts the benchmark through its RunBenchmark.cmd when it ships one.
    $benchmarkCmd = $Backend -eq 'OpenGL' -and (Test-Path -LiteralPath "$isolated/RunBenchmark.cmd")
    $arguments = "$rhi --playtest-benchmark"
    # The player's settings must not reach the measurement (#2163).
    $settingsFile = Join-Path $profile 'Local/KESTREL/Settings.yaml'
    New-Item -ItemType Directory -Path (Split-Path -Parent $settingsFile) -Force | Out-Null
    @('UserSettings:', '  SchemaVersion: 1', '  Display:', '    Mode: Windowed', '    VSync: true',
      '  Graphics:', '    Preset: Low') | Set-Content -LiteralPath $settingsFile -Encoding ascii
    $marker = '[Playtest] Start view complete, opening KestrelStress'
} elseif ($MenuRoundTrip) {
    # Four new games: each entered from the main menu, paused with Esc and left through the pause
    # menu's Return to main menu (#1759).
    $arguments = "$rhi --playtest-menu-roundtrip"
    $marker = '[Menu] Round trip passed'
} elseif ($Settings) {
    # Change and save settings, then read them back in a second launch (#1759).
    $arguments = "$rhi --playtest-settings-check"
    $marker = '[Menu] Settings read back from'
    $changed = Invoke-Kestrel "$rhi --playtest-settings" 'settings-change'
    if (-not $changed.Contains('[Menu] Settings changed, applied and saved to')) {
        throw 'The first launch did not change and save the settings.'
    }
    $settingsFile = Join-Path $profile 'Local/KESTREL/Settings.yaml'
    if (-not (Test-Path -LiteralPath $settingsFile -PathType Leaf)) {
        throw "No settings file at $settingsFile."
    }
    Copy-Item -LiteralPath $settingsFile -Destination (Join-Path $evidence 'Settings.yaml')
} elseif ($SaveLoad) {
    # The first launch saves a running game; the checked launch continues it (#1759).
    $arguments = "$rhi --playtest-save-load-check"
    $marker = '[Menu] Continued at second'
    $saved = Invoke-Kestrel "$rhi --playtest-save-load" 'save'
    $savedLine = [regex]::Match($saved, '\[Menu\] Saved (?<slot>\S+) at second (?<second>\d+): state (?<state>\S+)')
    if (-not $savedLine.Success) {
        throw 'The first launch did not save the game.'
    }
    # A new game saves to its own resort's slots, never to the shared quicksave_0 (#2163).
    if ($savedLine.Groups['slot'].Value -cne 'quicksave_resort-1_0' -or
        -not (Test-Path -LiteralPath "$isolated/Saves/quicksave_resort-1_0.olosave" -PathType Leaf)) {
        throw "The first save of a new game went to $($savedLine.Groups['slot'].Value), not quicksave_resort-1_0."
    }
} else {
    # The smoke opens on the Credits page, so the shipped licence notices are drawn.
    $arguments = "$rhi --playtest-smoke --playtest-credits"
    $marker = '[Playtest] Launcher rendered and exiting'
}

$logText = Invoke-Kestrel $arguments 'launch' -BenchmarkCmd:$benchmarkCmd
if ($Benchmark -and -not ($logText -match '\[Settings\] .*vsync on, graphics Low')) {
    throw 'The benchmark check did not start from the saved Low preset and vertical sync.'
}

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
    if (-not $Benchmark -and -not $FirstDescent -and $menuChecks.Count -eq 0) {
        $creditsFile = Join-Path $isolated 'Assets/Credits/Credits.yaml'
        # Only Attributions are shown. Assets also has Notice keys (licence file paths).
        $credits = Get-Content -LiteralPath $creditsFile -Raw
        $attributions = [regex]::Match($credits, '(?ms)^Attributions:.*?(?=^\w|\z)').Value
        $entries = [regex]::Matches($attributions, '(?m)^[ \t]+(?:-[ \t]+)?Notice:').Count
        if ($entries -lt 1 -or -not $logText.Contains("[Playtest] Loaded $entries credit entries") -or
            -not $logText.Contains("[Playtest] Credits page shows $entries entries, ")) {
            throw "The Credits page did not show all $entries packaged credit entries."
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
        if ($benchmarkCmd -and $files.Count -gt 0) {
            # The command leaves a copy of the report where the player started it.
            $copy = Join-Path $isolated $files[0].Name
            if (-not (Test-Path -LiteralPath $copy -PathType Leaf) -or
                (Get-FileHash -LiteralPath $copy).Hash -ne (Get-FileHash -LiteralPath $files[0].FullName).Hash) {
                throw 'RunBenchmark.cmd did not copy the report next to itself.'
            }
        }
        # A -Settings run launches twice before this check, each writing its session report.
        $expectedReports = if (($Settings -or $SaveLoad) -and $mode -eq 'session') { 2 } else { 1 }
        if ($files.Count -ne $expectedReports) { throw "Expected $expectedReports $mode report(s), found $($files.Count)." }
        # The checked launch's own report: the one its log names by absolute path.
        $written = @($files | Where-Object { $logText.Contains("[Playtest] Wrote $($_.FullName)") })
        if ($written.Count -ne 1) {
            throw "Missing absolute path for the $mode report."
        }
        $report = Get-Content -LiteralPath $written[0].FullName -Raw | ConvertFrom-Json
        $fields = @(
            'schemaVersion', 'mode', 'buildId', 'commit', 'contentFingerprint', 'gpu', 'driver',
            'backend', 'preset', 'vsync', 'machine', 'renderingPath', 'resolution', 'peakProcessLifetimeRamBytes'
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
            $fields += $measurements + 'slowStretches' + 'play' + 'graphics'
        }
        if (Compare-Object $fields @($report.PSObject.Properties.Name)) {
            throw "Unexpected fields in the $mode report."
        }
        if ($report.schemaVersion -ne $schema -or $report.mode -ne $mode -or $report.buildId -ne $buildId -or
            $report.commit -ne $commit -or $report.contentFingerprint -cne $fingerprint -or
            $report.backend -ne $Backend -or $report.resolution.width -lt 1 -or $report.resolution.height -lt 1) {
            throw "The $mode report did not match the launched build."
        }
        $machine = $report.machine
        if (-not $machine.processor -or $machine.logicalProcessors -lt 1 -or $machine.physicalRamBytes -lt 1GB -or
            $machine.windows -notmatch '^\d+\.\d+\.\d+$') {
            throw "The $mode report does not say which computer it was made on."
        }
        if ($Benchmark -and ($report.preset -cne 'High' -or $report.vsync -ne $false)) {
            throw "The saved settings changed the benchmark: preset $($report.preset), vsync $($report.vsync)."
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
        Copy-Item -LiteralPath $written[0].FullName -Destination (Join-Path $evidence "$mode.json")
    }
}

if ($SaveLoad) {
    $loaded = [regex]::Match($logText, '\[Menu\] Continued at second (?<second>\d+): state (?<state>\S+)')
    if (-not $loaded.Success -or $loaded.Groups['second'].Value -ne $savedLine.Groups['second'].Value -or
        $loaded.Groups['state'].Value -cne $savedLine.Groups['state'].Value) {
        throw "Continue did not restore the saved world: saved second $($savedLine.Groups['second'].Value) state $($savedLine.Groups['state'].Value), loaded $($loaded.Value)."
    }
}

if ($Settings) {
    # A settings file nobody can read: the launch must say so, keep the file and use the defaults,
    # which open borderless fullscreen.
    $settingsFile = Join-Path $profile 'Local/KESTREL/Settings.yaml'
    Set-Content -LiteralPath $settingsFile -Value 'UserSettings: [SchemaVersion: 1, Display: {Mode: Windowed' -Encoding ascii
    $corrupt = Invoke-Kestrel "$rhi --playtest-smoke" 'settings-corrupt'
    if (-not ($corrupt -match '\[Settings\] .*Settings\.yaml could not be read: .*Using the defaults') -or
        -not $corrupt.Contains('[Settings] Borderless') -or
        -not (Test-Path -LiteralPath "$settingsFile.unreadable" -PathType Leaf)) {
        throw 'A corrupt settings file did not fall back loudly to the defaults and keep the file.'
    }
}

Write-Host "Verified KESTREL $buildId ($commit), content $fingerprint, $Backend, exit 0. Evidence in $evidence."
