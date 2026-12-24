<#
.SYNOPSIS
  Fills a new build tree's vcpkg_installed from a finished tree of another worktree.

.DESCRIPTION
  A first configure otherwise unpacks every package from vcpkg's binary cache again, although a
  finished worktree on the same disk holds the identical files (#2212).

  vcpkg decides whether they are identical. `vcpkg install --dry-run`, asked for an empty tree with
  the arguments the configure will use, names the ABI hash of every package this worktree needs.
  That hash covers the port's files, the triplet, the compiler, the features, the tools and the
  dependencies. A tree is taken only when it holds exactly those packages with exactly those
  hashes. Anything else is left to the normal install, after saying what differs.

  The files are hard links, so a tree costs a few megabytes instead of 4.7 GB. That is safe because
  nobody writes into an installed file: vcpkg removes a file before it installs another in its
  place, and our builds only read. A later `vcpkg install` in one worktree therefore replaces that
  worktree's links and leaves the others alone. vcpkg's own records (the vcpkg/ folder) are written
  in place, so they are copied.

  Everything is put together in <InstalledDir>.seeding and renamed at the end, so an interrupted
  run never leaves a tree that looks finished.

  Exit code 0: the packages are in place. 2: they are not, the reason is printed, install as usual.

.PARAMETER InstalledDir
  The vcpkg_installed directory to create.

.PARAMETER CheckDir
  Where vcpkg keeps its working files for the dry run. Default: olo-vcpkg-check in the shared git
  directory. It is not VCPKG_ROOT's buildtrees, because a running install holds the lock there,
  for the length of the install. It is shared between worktrees because checking out the
  port recipes takes most of a first dry run.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string] $InstalledDir,
    [Parameter(Mandatory = $true)][string] $VcpkgRoot,
    [Parameter(Mandatory = $true)][string] $ManifestDir,
    [Parameter(Mandatory = $true)][string] $TargetTriplet,
    [string] $HostTriplet = '',
    # Semicolon-separated, as CMake holds them.
    [string] $OverlayPorts = '',
    [string] $OverlayTriplets = '',
    [string] $Features = '',
    [string] $CheckDir = '',
    [int] $CheckTimeoutMinutes = 10
)

$ErrorActionPreference = 'Stop'
$clock = [System.Diagnostics.Stopwatch]::StartNew()

function Write-Note([string] $Text) { Write-Host "-- vcpkg packages: $Text" }

function Exit-NotSeeded([string] $Reason) {
    Write-Note "$Reason Installing them as usual."
    exit 2
}

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;

public static class OloPackageLinks
{
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool CreateHardLinkW(string link, string existing, IntPtr security);

    private static string Long(string path) { return @"\\?\" + Path.GetFullPath(path); }

    // Entries are the lines of vcpkg's .list files: '/' ends a directory. Returns the number of
    // files linked and the number copied because the file system could not link them.
    public static int[] Take(string from, string to, string[] entries)
    {
        var files = new List<string>();
        var listed = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (string entry in entries)
        {
            if (entry.EndsWith("/"))
                Directory.CreateDirectory(Long(Path.Combine(to, entry)));
            else
            {
                files.Add(entry);
                listed.Add(entry.TrimStart('/').Replace('/', Path.DirectorySeparatorChar));
            }
        }
        // Validate completeness against the donor tree's actual installed files on disk: every file
        // outside vcpkg/ must be accounted for by the union of the .list files.
        string fromRoot = Path.GetFullPath(from).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
        string longFromRoot = Long(fromRoot);
        foreach (string sub in Directory.GetDirectories(longFromRoot))
        {
            if (string.Equals(Path.GetFileName(sub), "vcpkg", StringComparison.OrdinalIgnoreCase))
                continue;
            foreach (string file in Directory.GetFiles(sub, "*", SearchOption.AllDirectories))
            {
                string rel = file.Substring(longFromRoot.Length + 1);
                if (!listed.Contains(rel))
                    throw new IOException("unlisted file in donor tree: " + rel + " (package list is incomplete)");
            }
        }
        int linked = 0, copied = 0;
        Parallel.ForEach(files, new ParallelOptions { MaxDegreeOfParallelism = 8 }, file =>
        {
            string source = Long(Path.Combine(from, file)), target = Long(Path.Combine(to, file));
            if (CreateHardLinkW(target, source, IntPtr.Zero))
            {
                Interlocked.Increment(ref linked);
                return;
            }
            int error = Marshal.GetLastWin32Error();
            // Invalid function and not supported: no hard links here. Then: another volume, and
            // NTFS's limit of 1024 links to one file.
            if (error != 1 && error != 50 && error != 17 && error != 1142)
                throw new IOException(file + ": " + new Win32Exception(error).Message);
            File.Copy(source, target);
            Interlocked.Increment(ref copied);
        });
        return new[] { linked, copied };
    }
}
'@

# What vcpkg recorded about an installed tree: 'port:triplet' -> ABI hash. Unfinished is a sentence
# when an install into it never ended or is running now.
function Read-InstalledTree([string] $Dir) {
    $statusFile = Join-Path $Dir 'vcpkg/status'
    $status = [System.IO.File]::ReadAllText($statusFile)
    $tree = @{ Dir = $Dir; Status = $status; Written = [System.IO.File]::GetLastWriteTimeUtc($statusFile)
               Packages = @{}; Lists = @(); Unfinished = '' }
    foreach ($paragraph in ($status -split '\r?\n\r?\n')) {
        $field = @{}
        foreach ($line in ($paragraph -split '\r?\n')) {
            if ($line -match '^([A-Za-z-]+): (.*)$') { $field[$Matches[1]] = $Matches[2] }
        }
        if (-not $field['Package']) { continue }
        $name = "$($field['Package']):$($field['Architecture'])"
        if ($field['Status'] -ne 'install ok installed') {
            $tree.Unfinished = "$name is '$($field['Status'])'"
        }
        if ($field['Feature']) { continue }
        $tree.Packages[$name] = [string] $field['Abi']
        $tree.Lists += @{
            File = "$($field['Package'])_$($field['Version'])_$($field['Architecture']).list"
            AbiInfo = "$($field['Architecture'])/share/$($field['Package'])/vcpkg_abi_info.txt"
        }
    }
    # vcpkg records each step of an install here and folds it into the status file afterwards.
    $updates = Join-Path $Dir 'vcpkg/updates'
    if ((Test-Path -LiteralPath $updates) -and [System.IO.Directory]::GetFileSystemEntries($updates).Count) {
        $tree.Unfinished = 'its install has not ended'
    }
    if (-not $tree.Packages.Count) { $tree.Unfinished = 'it records no package' }
    return $tree
}

# Every vcpkg_installed with a status file in this repository's worktrees.
function Get-InstalledDirs {
    $own = [System.IO.Path]::GetFullPath($InstalledDir)
    foreach ($line in @(git -C $ManifestDir worktree list --porcelain)) {
        if ($line -notmatch '^worktree (.+)$') { continue }
        $root = $Matches[1]
        if (-not (Test-Path -LiteralPath $root)) { continue }
        foreach ($build in [System.IO.Directory]::GetDirectories($root, 'build*')) {
            $dir = [System.IO.Path]::GetFullPath((Join-Path $build 'vcpkg_installed'))
            if ($dir -ne $own -and (Test-Path -LiteralPath (Join-Path $dir 'vcpkg/status'))) { $dir }
        }
    }
}

# The packages this worktree needs, by name, and for each the inputs of its ABI hash.
function Get-NeededPackages([string] $ScratchDir) {
    $planFile = Join-Path $ScratchDir 'plan.config'
    $psi = [System.Diagnostics.ProcessStartInfo]::new((Join-Path $VcpkgRoot 'vcpkg.exe'))
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.WorkingDirectory = $ManifestDir
    # The arguments of vcpkg.cmake's own `vcpkg install`, with private directories.
    $arguments = @('install', '--dry-run', '--debug', '--triplet', $TargetTriplet, '--vcpkg-root', $VcpkgRoot,
        '--x-wait-for-lock', "--x-manifest-root=$ManifestDir", "--x-install-root=$ScratchDir",
        "--x-buildtrees-root=$CheckDir/buildtrees", "--x-packages-root=$CheckDir/packages",
        "--x-write-nuget-packages-config=$planFile")
    if ($HostTriplet) { $arguments += "--host-triplet=$HostTriplet" }
    foreach ($dir in ($OverlayPorts -split ';' -ne '')) { $arguments += "--overlay-ports=$dir" }
    foreach ($dir in ($OverlayTriplets -split ';' -ne '')) { $arguments += "--overlay-triplets=$dir" }
    foreach ($feature in ($Features -split ';' -ne '')) { $arguments += "--x-feature=$feature" }
    foreach ($argument in $arguments) { $psi.ArgumentList.Add($argument) }

    $process = [System.Diagnostics.Process]::Start($psi)
    $output = $process.StandardOutput.ReadToEndAsync()
    $errors = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit($CheckTimeoutMinutes * 60000)) {
        $process.Kill($true)
        Exit-NotSeeded "vcpkg's check did not finish in $CheckTimeoutMinutes minutes."
    }
    $text = $output.Result
    if ($process.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $planFile)) {
        $tail = @(($text + "`n" + $errors.Result) -split '\r?\n' -notmatch '^\[DEBUG\]' -ne '') | Select-Object -Last 8
        $tail | ForEach-Object { Write-Host "--   $_" }
        Exit-NotSeeded "vcpkg's check failed (exit code $($process.ExitCode))."
    }

    $packages = @{}
    foreach ($package in ([xml] (Get-Content -LiteralPath $planFile -Raw)).SelectNodes('//package')) {
        # A port name has no underscore, and the hash ends the version.
        if ($package.id -notmatch '^(.+)_([^_]+)$') { throw "unexpected package id '$($package.id)'" }
        $name = "$($Matches[1]):$($Matches[2])"
        if ($package.version -notmatch '-vcpkg([0-9a-f]{64})$') { throw "no ABI hash in '$($package.version)'" }
        $packages[$name] = $Matches[1]
    }
    if (-not $packages.Count) { throw 'vcpkg named no package' }

    $inputs = @{}
    $current = $null
    foreach ($line in ($text -split '\r?\n')) {
        if ($line -match '^\[DEBUG\] <abientries for (.+)>$') { $current = $inputs[$Matches[1]] = @{} }
        elseif ($line -match '^\[DEBUG\] </abientries>') { $current = $null }
        elseif ($null -ne $current -and $line -match '^\[DEBUG\]\s+([^|]+)\|(.*)$') { $current[$Matches[1]] = $Matches[2] }
    }
    return @{ Packages = $packages; Inputs = $inputs }
}

# Why a finished tree does not fit, as short phrases. $Different holds the packages both have.
function Get-Differences($Needed, $Tree, [string[]] $Different, [string[]] $Missing, [string[]] $Extra) {
    $phrases = [ordered] @{}
    $changedPorts = @($Different | ForEach-Object { ($_ -split ':')[0] })
    foreach ($name in $Different) {
        $port, $triplet = $name -split ':'
        $infoFile = Join-Path $Tree.Dir "$triplet/share/$port/vcpkg_abi_info.txt"
        if (-not $Needed.Inputs[$name] -or -not (Test-Path -LiteralPath $infoFile)) { continue }
        $there = @{}
        foreach ($line in [System.IO.File]::ReadAllLines($infoFile)) {
            $key, $value = $line -split ' ', 2
            $there[$key] = $value
        }
        $here = $Needed.Inputs[$name]
        foreach ($key in @(@($here.Keys) + @($there.Keys) | Sort-Object -Unique)) {
            if ($here[$key] -ceq $there[$key]) { continue }
            # A dependency's own hash changed: that port is reported itself.
            if ($key -in $changedPorts) { continue }
            if ($key -eq 'triplet_abi') {
                $hereParts = @("$($here[$key])" -split '-')
                $thereParts = @("$($there[$key])" -split '-')
                if ($hereParts[0] -ne $thereParts[0]) { $phrases["triplet $triplet"] = 1 }
                if ($hereParts[1] -ne $thereParts[1]) { $phrases["vcpkg's toolchain file"] = 1 }
                if ($hereParts[2] -ne $thereParts[2]) { $phrases['compiler'] = 1 }
            }
            elseif ($key -in 'cmake', 'powershell') { $phrases["$key $($here[$key]) (there $($there[$key]))"] = 1 }
            elseif ($key -eq 'features') { $phrases["features of $port ($($here[$key]), there $($there[$key]))"] = 1 }
            else { $phrases["port $port ($key)"] = 1 }
        }
    }
    if ($Missing) { $phrases["not installed there: $(($Missing | Sort-Object) -join ', ')"] = 1 }
    if ($Extra) { $phrases["not wanted here: $(($Extra | Sort-Object) -join ', ')"] = 1 }
    if (-not $phrases.Count) { $phrases["packages $(($Different | Sort-Object) -join ', ')"] = 1 }
    $shown = @($phrases.Keys | Select-Object -First 6)
    if ($phrases.Count -gt 6) { $shown += "$($phrases.Count - 6) more" }
    return $shown -join '; '
}

# Links one finished tree into place. Throws when the tree turns out not to be whole.
function Copy-InstalledTree($Tree, [string] $Staging) {
    [void] [System.IO.Directory]::CreateDirectory("$Staging/vcpkg/info")
    [void] [System.IO.Directory]::CreateDirectory("$Staging/vcpkg/updates")
    $entries = [System.Collections.Generic.List[string]]::new()
    foreach ($list in $Tree.Lists) {
        $source = Join-Path $Tree.Dir "vcpkg/info/$($list.File)"
        $text = [System.IO.File]::ReadAllText($source)
        $lines = @($text -split '\r?\n' -ne '')
        if (-not $text.EndsWith("`n") -or $lines -cnotcontains $list.AbiInfo) {
            throw "$($list.File) is incomplete"
        }
        [System.IO.File]::Copy($source, "$Staging/vcpkg/info/$($list.File)")
        $entries.AddRange([string[]] $lines)
    }
    $counts = [OloPackageLinks]::Take($Tree.Dir, $Staging, $entries.ToArray())

    # An install that ran there meanwhile shows in vcpkg's records: it writes them before it
    # touches a package.
    $after = Read-InstalledTree $Tree.Dir
    if ($after.Unfinished -or $after.Written -ne $Tree.Written -or $after.Status -cne $Tree.Status) {
        throw 'it changed while it was being read'
    }
    [System.IO.File]::WriteAllText("$Staging/vcpkg/status", $Tree.Status)
    $manifest = @{ 'manifest-path' = (Join-Path $ManifestDir 'vcpkg.json').Replace('/', '\') } | ConvertTo-Json
    [System.IO.File]::WriteAllText("$Staging/vcpkg/manifest-info.json", $manifest)
    return $counts
}

$InstalledDir = [System.IO.Path]::GetFullPath($InstalledDir)
$ManifestDir = [System.IO.Path]::GetFullPath($ManifestDir)
$staging = "$InstalledDir.seeding"
$scratch = "$InstalledDir.check"
try {
    # A first vcpkg run that waited for its lock and was stopped leaves these behind, and nothing
    # else. Any other file belongs to an install that began, which vcpkg can continue.
    $blank = 'vcpkg-running.lock', 'compiler-file-hash-cache.json', 'manifest-info.json'
    if (Test-Path -LiteralPath $InstalledDir) {
        $begun = @([System.IO.Directory]::GetFiles($InstalledDir, '*', 'AllDirectories') |
            Where-Object { [System.IO.Path]::GetFileName($_) -notin $blank })
        if ($begun) { Exit-NotSeeded 'an install into this tree has already begun.' }
    }

    if (-not $CheckDir) {
        $common = git -C $ManifestDir rev-parse --path-format=absolute --git-common-dir
        if ($LASTEXITCODE -ne 0) { Exit-NotSeeded 'this is not a git checkout, so there is no other worktree.' }
        $CheckDir = "$common/olo-vcpkg-check"
    }
    $trees = @(Get-InstalledDirs | ForEach-Object { Read-InstalledTree $_ })
    if (-not $trees) { Exit-NotSeeded 'no other worktree has them.' }

    foreach ($leftover in $staging, $scratch) {
        if (Test-Path -LiteralPath $leftover) { Remove-Item -LiteralPath $leftover -Recurse -Force }
    }
    Write-Note 'asking vcpkg which packages this tree needs'
    [void] [System.IO.Directory]::CreateDirectory($scratch)
    [void] [System.IO.Directory]::CreateDirectory($CheckDir)
    $needed = Get-NeededPackages $scratch
    $checkSeconds = $clock.Elapsed.TotalSeconds

    # Exact trees first, newest first; then the nearest of the others, to say what differs.
    $fitting = @()
    $nearest = $null
    foreach ($tree in ($trees | Sort-Object { $_.Written } -Descending)) {
        if ($tree.Unfinished) { continue }
        $different = @($needed.Packages.Keys | Where-Object { $tree.Packages.ContainsKey($_) -and $tree.Packages[$_] -cne $needed.Packages[$_] })
        $missing = @($needed.Packages.Keys | Where-Object { -not $tree.Packages.ContainsKey($_) })
        $extra = @($tree.Packages.Keys | Where-Object { -not $needed.Packages.ContainsKey($_) })
        $distance = $different.Count + $missing.Count + $extra.Count
        if ($distance -eq 0) { $fitting += $tree }
        elseif (-not $nearest -or $distance -lt $nearest.Distance) {
            $nearest = @{ Tree = $tree; Distance = $distance; Different = $different; Missing = $missing; Extra = $extra }
        }
    }

    foreach ($tree in $fitting) {
        try {
            $counts = Copy-InstalledTree $tree $staging
        }
        catch {
            Write-Note "not using $($tree.Dir): $($_.Exception.GetBaseException().Message)"
            if (Test-Path -LiteralPath $staging) { Remove-Item -LiteralPath $staging -Recurse -Force }
            continue
        }
        if (Test-Path -LiteralPath $InstalledDir) { Remove-Item -LiteralPath $InstalledDir -Recurse -Force }
        [System.IO.Directory]::Move($staging, $InstalledDir)
        $copied = if ($counts[1]) { ", $($counts[1]) copied" } else { '' }
        Write-Note ("{0} packages taken from {1} ({2} files linked{3}; vcpkg's check {4:n0} s, files {5:n0} s)" -f
            $needed.Packages.Count, $tree.Dir, $counts[0], $copied, $checkSeconds, ($clock.Elapsed.TotalSeconds - $checkSeconds))
        exit 0
    }

    if ($nearest) {
        $why = Get-Differences $needed $nearest.Tree $nearest.Different $nearest.Missing $nearest.Extra
        Exit-NotSeeded "no other worktree has the same ones. The nearest, $($nearest.Tree.Dir), differs in: $why."
    }
    $unfinished = @($trees | Where-Object { $_.Unfinished } | Select-Object -First 1)
    if ($unfinished) { Write-Note "not using $($unfinished[0].Dir): $($unfinished[0].Unfinished)" }
    Exit-NotSeeded 'no other worktree has a finished set.'
}
finally {
    foreach ($leftover in $staging, $scratch) {
        if (Test-Path -LiteralPath $leftover) { Remove-Item -LiteralPath $leftover -Recurse -Force -ErrorAction SilentlyContinue }
    }
}
