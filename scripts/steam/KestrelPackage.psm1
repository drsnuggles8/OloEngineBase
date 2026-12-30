#requires -Version 7.0
# The checks and texts the KESTREL package builders share (issue #2163). Kept apart from the
# builders so scripts/test_kestrel_package.py can run each one on made-up inputs, without a cook.
$ErrorActionPreference = 'Stop'

# The commit a package is built from. A changed or new file would be cooked into a package that
# names a commit without it.
function Get-KestrelCommit {
    param([Parameter(Mandatory)] [string]$Repo)
    $commit = git -C $Repo rev-parse --short=10 HEAD
    if ($LASTEXITCODE -ne 0 -or $commit -notmatch '^[0-9a-f]{10,40}$') {
        throw 'Could not identify the source commit.'
    }
    return $commit
}

# Playtest builds come from master. A branch may still be packed to try the packing, so this warns
# and never refuses. It compares with master as last fetched.
function Write-KestrelBranchWarning {
    param(
        [Parameter(Mandatory)] [string]$Repo,
        [Parameter(Mandatory)] [string]$Commit
    )
    git -C $Repo merge-base --is-ancestor $Commit refs/remotes/origin/master 2>$null
    $answer = $LASTEXITCODE
    $global:LASTEXITCODE = 0  # "no" is an answer, not a failure of the caller
    if ($answer -eq 1) {
        Write-Warning "Commit $Commit is not in origin/master (as last fetched). A build for the owner comes from master."
    } elseif ($answer -ne 0) {
        Write-Warning "Could not check whether commit $Commit is in origin/master. A build for the owner comes from master."
    }
}

function Assert-KestrelCheckout {
    param(
        [Parameter(Mandatory)] [string]$Repo,
        # After the cook: the commit it started from, and only what the cook reads. The editor
        # may have touched its own preference files.
        [string]$Commit
    )
    $paths = @()
    if ($Commit) {
        if ((Get-KestrelCommit $Repo) -ne $Commit) {
            throw "The checkout moved from $Commit while the package was built. Build it again."
        }
        $paths = @('--', 'OloEditor/KestrelProject', 'OloEditor/assets', 'OloEditor/Resources')
    }
    $changes = @(git -C $Repo status --porcelain @paths)
    if ($LASTEXITCODE -ne 0) { throw 'Could not read the state of the checkout.' }
    if ($changes.Count -gt 0) {
        throw "The checkout has changes the package's commit does not describe. Commit or remove them first:`n$($changes -join "`n")"
    }
}

# The cook succeeds when an asset did not load or a scene names a file it could not stage: it only
# warns, and the player gets a hole. The same for a scene, script, texture or font it could not copy. -Accept takes regular expressions for lines that are known to
# be harmless; each accepted line is printed.
function Assert-KestrelCookLog {
    param(
        [Parameter(Mandatory)] [string]$Path,
        [string[]]$Accept = @()
    )
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "The cook wrote no log at $Path." }
    $missing = @(Select-String -LiteralPath $Path -Pattern 'packaged game will not find', 'NOT in the pack',
            'Failed to load asset', 'Exception loading asset', '\[GameBuild\] Failed to copy', 'script copy failed',
            'Lua script scan of .* aborted', 'Mono runtime directory not found', 'ScriptCore assembly absent' |
        ForEach-Object { $_.Line })
    $refused = @()
    foreach ($line in $missing) {
        if ($Accept | Where-Object { $line -match $_ }) {
            Write-Warning "Accepted cook warning: $line"
        } else {
            $refused += $line
        }
    }
    if ($refused.Count -gt 0) {
        throw "The package is missing content (see $Path):`n$($refused -join "`n")"
    }
}

# What a player reaches from the launcher. Without its start scene the runtime opens another one, so
# a package that lost the launcher would still start.
function Assert-KestrelScenes {
    param([Parameter(Mandatory)] [string]$Package)
    foreach ($scene in @('KestrelShell', 'KestrelStart', 'KestrelStress')) {
        $file = Join-Path $Package "Scenes/Scenes/$scene.olo"
        if (-not (Test-Path -LiteralPath $file -PathType Leaf) -or (Get-Item -LiteralPath $file).Length -eq 0) {
            throw "The package has no $scene scene."
        }
    }
}

function Assert-KestrelManifest {
    param(
        [Parameter(Mandatory)] [string]$Manifest,
        [Parameter(Mandatory)] [string]$Commit
    )
    if ($Manifest -notmatch "(?m)^\s+Commit: $Commit\s*$" -or $Manifest -notmatch '(?m)^GameModule: Kestrel\s*$') {
        throw 'The packaged manifest does not describe this checkout and the Kestrel native module.'
    }
    $buildId = [regex]::Match($Manifest, '(?m)^  BuildId: ([A-Za-z0-9.+-]+)\s*$').Groups[1].Value
    if (-not $buildId) { throw 'The packaged manifest names no build.' }
    if ($buildId -match '-dirty$') {
        throw "The editor was built from a changed checkout ($buildId). Configure and build OloEditor and OloRuntime again from the clean commit."
    }
    return $buildId
}

# The packaged executable's own build, asked of the executable: it starts without a window, runs a
# few ticks and exits. An OloRuntime.exe left from an earlier build would otherwise be shipped under
# this build's name.
function Assert-KestrelRuntimeBuild {
    param(
        [Parameter(Mandatory)] [string]$Executable,
        [Parameter(Mandatory)] [string]$WorkingDirectory,
        [Parameter(Mandatory)] [string]$BuildId,
        [Parameter(Mandatory)] [string]$Log
    )
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.FileName = $Executable
    $start.WorkingDirectory = $WorkingDirectory
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.Environment['OLO_LOG_FILE'] = $Log
    $start.ArgumentList.Add('--smoke-test')
    $process = [Diagnostics.Process]::Start($start)
    try {
        if (-not $process.WaitForExit(120000)) {
            $process.Kill($true)
            throw "The packaged executable did not end its self-check (see $Log)."
        }
        if ($process.ExitCode -ne 0) { throw "The packaged executable's self-check exited with $($process.ExitCode) (see $Log)." }
    } finally {
        $process.Dispose()
    }
    $own = [regex]::Match((Get-Content -LiteralPath $Log -Raw), '\[OloEngine Game\] Build: (?<id>[^\r\n]+)')
    if (-not $own.Success -or $own.Groups['id'].Value -cne $BuildId) {
        throw "The packaged executable is build '$($own.Groups['id'].Value)', but the package says '$BuildId'. Build OloRuntime again."
    }
}

# A crash dump from a tester is unreadable without the PDB of the exact executable, and the next
# build overwrites it. Kept beside the package, never in it.
function Save-KestrelSymbols {
    param(
        [Parameter(Mandatory)] [string]$Runtime,
        [Parameter(Mandatory)] [string]$Destination,
        [Parameter(Mandatory)] [string]$BuildId
    )
    $pdb = [IO.Path]::ChangeExtension($Runtime, '.pdb')
    if (-not (Test-Path -LiteralPath $pdb -PathType Leaf) -or (Get-Item -LiteralPath $pdb).Length -eq 0) {
        throw "No symbols at $pdb. A crash in this package could not be read."
    }
    New-Item -ItemType Directory -Path $Destination -Force | Out-Null
    Copy-Item -LiteralPath $pdb, $Runtime -Destination $Destination
    $exe = (Get-FileHash -LiteralPath $Runtime -Algorithm SHA256).Hash
    @("Symbols for KESTREL $BuildId", "$exe  $([IO.Path]::GetFileName($Runtime)) (shipped as KESTREL.exe)") |
        Set-Content -LiteralPath (Join-Path $Destination 'symbols.txt') -Encoding ascii
}

function Get-KestrelPlaytestReadme {
    param([Parameter(Mandatory)] [string]$BuildId, [Parameter(Mandatory)] [string]$Commit)
    return @"
KESTREL | First Descent
Windows x64, owner-local playtest
Build $BuildId ($Commit)

INSTALL
Extract the entire ZIP into a new folder you can write to, for example
%USERPROFILE%\Games\FirstDescent. Do not use Program Files: the game keeps its
saves and its log in its own folder. Keep all files together.
No build, download, installation or sign-in is needed.

START
Double-click KESTREL.exe in the KESTREL folder. It uses OpenGL.

To start on Vulkan, open PowerShell in the KESTREL folder and run

.\KESTREL.exe --rhi=vulkan

The window title ends in [Vulkan] then. The first start on either one prepares
shaders and can take a few minutes.

PLAY
Esc opens the pause menu. Save there keeps a save under a name you choose.
New game asks for the name of your resort. Every resort has three quick saves of
its own, made with F5, so a new game never replaces the saves of another one.
Load in the main menu lists all saves by resort and can delete them.
To keep your saves when you get a new build, copy the Saves folder from the old
KESTREL folder into the new one. Saves of another version are listed, but the
new build may not be able to load them. F8 opens the feedback form.
Settings > Controls lists the keys. They cannot be changed in this build.

BENCHMARK
Choose Benchmark in the main menu to measure the start view and the busiest view
at 1920x1080. It always measures the High preset with vertical sync off, whatever
your settings are, and gives you your settings back afterwards.
When it finishes, choose Open folder to find the report, or paste this path
into File Explorer and look for the newest benchmark-*.json file.
%LOCALAPPDATA%\KESTREL\PlaytestReports
The report names your processor, memory, graphics card, driver and Windows
version. It is not uploaded.

IF SOMETHING GOES WRONG
Keep OloEngine.log and the folders Logs and CrashReports from the KESTREL folder,
if they are there, and send them with the build line above. Logs holds the
logs of the runs before the last one.

Credits and licence notices are available in the launcher and in Assets\Credits\Credits.yaml.
Please keep this build and your feedback private.
"@
}

function Get-KestrelBenchmarkReadme {
    param([Parameter(Mandatory)] [string]$BuildId, [Parameter(Mandatory)] [string]$Commit)
    return @"
KESTREL    /    Slice Valley benchmark
Build $BuildId ($Commit)

Extract the whole ZIP to a folder you can write to, then double-click

RunBenchmark.cmd

Leave the window open through shader preparation and both 300-frame passes.
The report labels the start view (KestrelStart) and busiest view (KestrelStress).
The benchmark sets a 1920x1080 window. Please leave it at that size.
It always measures the High preset with vertical sync off, whatever the game's
saved settings are.
The game checks Vulkan capabilities and uses OpenGL for comparison with the Radeon run.
The report, benchmark-*.json, is copied next to RunBenchmark.cmd. The original is under
%LOCALAPPDATA%\KESTREL\PlaytestReports. The window stays open until you press a key.
The report names the build, the processor, the memory, the Windows version, the graphics
card and its driver, the scenes, counts and timings.
Nothing is uploaded. Review the JSON before returning it privately if you choose.
If the run fails, keep OloEngine.log. No second run is needed.

Was it easy to follow congestion while zooming and find the report unaided?
See the launcher Credits and Assets/Credits/Credits.yaml for content attributions.
"@
}

# The owner's page beside the ZIPs. What stays the same is written here; what is new in a build has
# to be written by hand, and $PageGap marks where.
$PageGap = 'TO WRITE'

function Get-KestrelOwnerPage {
    param(
        [Parameter(Mandatory)] [string]$Checkpoint,
        [Parameter(Mandatory)] [string]$Commit,
        [Parameter(Mandatory)] [string]$Playtest,
        [Parameter(Mandatory)] [string]$Benchmark,
        [Parameter(Mandatory)] [datetime]$Date
    )
    $day = $Date.ToString('d MMMM yyyy', [cultureinfo]::InvariantCulture)
    return @"
# KESTREL ${Checkpoint}: read me first

Build $Commit, $day. The same number stands at the bottom of the main menu.

| File | For which PC |
|---|---|
| ``Playtest\KESTREL`` | your main PC: the playtest, already unpacked |
| ``$Playtest`` | the same as a ZIP |
| ``$Benchmark`` | the GTX 1660 SUPER PC: only measures speed |

## Start the game

- **Vulkan:** open PowerShell in ``Playtest\KESTREL`` and run ``.\KESTREL.exe --rhi=vulkan``. The window title ends in [Vulkan].
- **OpenGL:** double-click ``KESTREL.exe``.

The first start of each prepares shaders and takes longer.

## Try this in 20 minutes

${PageGap}: what to try, and what is new since the last build.

## Benchmark on the GTX 1660 SUPER

1. Unpack, double-click ``RunBenchmark.cmd`` and leave the window alone until the text says it is finished. This is OpenGL.
2. **Send back the file ``benchmark-....json``** that then lies next to ``RunBenchmark.cmd``.
3. If you like, Vulkan too: ``.\KESTREL.exe --rhi=vulkan --playtest-benchmark``. That file lands in ``%LOCALAPPDATA%\KESTREL\PlaytestReports``; send the newest one.

## Known, not good yet

${PageGap}: the known limits, in plain words, and what nobody has checked.

## If something goes wrong

Keep ``OloEngine.log`` and, if they are there, the folders ``Logs`` (the runs before the last one) and ``CrashReports``, all in the ``KESTREL`` folder. F8 in the game opens a feedback form.
"@
}

# Puts checked ZIPs where the owner plays them: the ZIPs, the page, the symbols and the playtest
# unpacked in Playtest/. Returns whether the page still has gaps.
function Publish-KestrelCandidate {
    param(
        [Parameter(Mandatory)] [string]$Target,
        [Parameter(Mandatory)] [string]$Playtest,
        [Parameter(Mandatory)] [string]$Benchmark,
        [Parameter(Mandatory)] [string]$Symbols,
        [Parameter(Mandatory)] [string]$Page
    )
    Assert-KestrelNewFolder $Target
    # Without the PDB of this exact executable nobody can read a crash from it.
    if (-not (Test-Path -LiteralPath "$Symbols/OloRuntime.pdb" -PathType Leaf)) {
        throw "$Symbols holds no OloRuntime.pdb."
    }
    # From here to the end nobody else delivers into this folder, so the clean-up below can only
    # remove what this call wrote.
    $lock = Lock-KestrelFolder $Target
    try {
        Assert-KestrelNewFolder $Target  # again: another delivery may have ended in between
        $existed = Test-Path -LiteralPath $Target
        try {
            Copy-KestrelCandidate -Target $Target -Playtest $Playtest -Benchmark $Benchmark -Symbols $Symbols -Page $Page
        } catch {
            # Half a delivery looks like a whole one, and it would block the next try. The folder was empty or new.
            if (Test-Path -LiteralPath $Target) {
                Get-ChildItem -LiteralPath $Target -Force | Remove-Item -Recurse -Force -ErrorAction Continue
                if (-not $existed) { Remove-Item -LiteralPath $Target -Recurse -Force -ErrorAction Continue }
            }
            throw
        }
    } finally {
        $lock.Dispose()
    }
    return $Page.Contains($PageGap)
}

# Reserves a folder with a new file beside it. Windows removes the file with the handle, so a process
# that dies leaves no reservation behind. A file that is there already is never opened: closing it would
# delete it, and it may be somebody else's.
function Lock-KestrelFolder([string]$Path) {
    $file = [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($Path)) + '.lock'
    New-Item -ItemType Directory -Path (Split-Path -Parent $file) -Force | Out-Null
    try {
        return [IO.FileStream]::new($file, [IO.FileMode]::CreateNew, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None,
            1, [IO.FileOptions]::DeleteOnClose)
    } catch {
        throw "Another delivery into $Path is running, or $file is left over or cannot be written: $($_.Exception.GetBaseException().Message)"
    }
}

function Copy-KestrelCandidate([string]$Target, [string]$Playtest, [string]$Benchmark, [string]$Symbols, [string]$Page) {
    New-Item -ItemType Directory -Path "$Target/symbols" -Force | Out-Null
    Copy-Item -LiteralPath $Playtest, "$Playtest.sha256", $Benchmark -Destination $Target
    foreach ($zip in @($Playtest, $Benchmark)) {
        $copy = Join-Path $Target (Split-Path -Leaf $zip)
        if ((Get-FileHash -LiteralPath $copy).Hash -ne (Get-FileHash -LiteralPath $zip).Hash) {
            throw "$copy differs from the ZIP that was checked."
        }
    }
    Get-ChildItem -LiteralPath $Symbols -File | Copy-Item -Destination "$Target/symbols"
    [IO.Compression.ZipFile]::ExtractToDirectory((Join-Path $Target (Split-Path -Leaf $Playtest)), "$Target/Playtest")
    if (-not (Test-Path -LiteralPath "$Target/Playtest/KESTREL/KESTREL.exe" -PathType Leaf)) {
        throw "The unpacked playtest in $Target has no KESTREL.exe."
    }
    Set-Content -LiteralPath "$Target/READ-ME-FIRST.md" -Value $Page -Encoding utf8
}

# One folder holds one candidate: a second one in it would leave the owner two builds to choose from.
function Assert-KestrelNewFolder {
    param([Parameter(Mandatory)] [string]$Path)
    # Asked before the build: a missing drive would otherwise show only when the ZIPs are copied.
    $root = [IO.Path]::GetPathRoot([IO.Path]::GetFullPath($Path))
    if (-not (Test-Path -LiteralPath $root)) { throw "$root does not exist. Name another -Destination." }
    if (Get-ChildItem -LiteralPath $Path -Force -ErrorAction SilentlyContinue) {
        throw "$Path is not empty. Name another -Destination."
    }
}

Export-ModuleMember -Function *-Kestrel*
