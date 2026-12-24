<#
.SYNOPSIS
  Fills a new worktree's fetched sources (OloEngine/vendor) from another worktree's clones.

.DESCRIPTION
  FetchContent runs a CMake sub-build of about 25 processes for each repository it fetches. With
  two builds running, where starting a process takes 0.1 to 0.35 s, the 13 of them took 126 to
  186 s: more than half of a first configure (#2212).

  For each repository the CMake files pin to a commit, this clones another worktree's copy to the
  directory FetchContent would use (<BaseDir>/<name>-src), checks out exactly the pinned commit and
  writes the commit into .git/olo-pin. cmake/FirstConfigure.cmake then tells FetchContent that the
  sources are there, as long as the CMake files still pin that commit.

  Left to FetchContent: a repository with a patch step or submodules, one that is there already,
  and one no other worktree has at that commit.

.PARAMETER PinFiles
  The CMake files that declare the repositories, semicolon-separated.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string] $BaseDir,
    [Parameter(Mandatory = $true)][string] $SourceDir,
    [Parameter(Mandatory = $true)][string] $PinFiles
)

$ErrorActionPreference = 'Stop'
$clock = [System.Diagnostics.Stopwatch]::StartNew()
$BaseDir = [System.IO.Path]::GetFullPath($BaseDir)

$pins = foreach ($file in ($PinFiles -split ';' -ne '')) {
    $text = [System.IO.File]::ReadAllText($file) -replace '("(?s:\\.|[^"\\])*")|#[^\r\n]*', '$1'
    foreach ($call in [regex]::Matches($text, '(?:FetchContent_Declare\s*\(|CPMAddPackage\s*\(\s*NAME)\s*([\w.-]+)((?:"(?s:\\.|[^"\\])*"|[^()"])*)\)')) {
        $arguments = $call.Groups[2].Value
        if ($arguments -match '\b(PATCH_COMMAND|PATCHES|SOURCE_DIR|GIT_SUBMODULES)\b') { continue }
        if ($arguments -cnotmatch '\bGIT_TAG\s+([0-9a-f]{40})\b') { continue }
        $commit = $Matches[1]
        if ($arguments -match '\bGIT_REPOSITORY\s+(?:"([^"]+)"|([^\s"]+))') { $url = "$($Matches[1])$($Matches[2])" }
        elseif ($arguments -match '\bGITHUB_REPOSITORY\s+"?([^\s"]+)') { $url = "https://github.com/$($Matches[1]).git" }
        else { continue }
        @{ Name = $call.Groups[1].Value.ToLowerInvariant(); Commit = $commit; Url = $url }
    }
}

# Every worktree's two possible places: the clang-cl presets' and the msvc preset's.
$vendors = foreach ($line in @(git -C $SourceDir worktree list --porcelain)) {
    if ($line -match '^worktree (.+)$') { "$($Matches[1])/OloEngine/vendor/clang"; "$($Matches[1])/OloEngine/vendor" }
}
$jobs = foreach ($pin in $pins) {
    $target = Join-Path $BaseDir "$($pin.Name)-src"
    if (Test-Path -LiteralPath $target) { continue }
    foreach ($vendor in $vendors) {
        $head = "$vendor/$($pin.Name)-src/.git/HEAD"
        # FetchContent checks the commit out detached, so HEAD holds its hash.
        if ((Test-Path -LiteralPath $head) -and [System.IO.File]::ReadAllText($head).Trim() -eq $pin.Commit) {
            @{ Pin = $pin; From = "$vendor/$($pin.Name)-src"; Target = $target }
            break
        }
    }
}
if (-not $jobs) {
    Write-Host '-- fetched sources: no other worktree has them; fetching as usual'
    exit 0
}

[void] [System.IO.Directory]::CreateDirectory($BaseDir)
$taken = @($jobs | ForEach-Object -ThrottleLimit 6 -Parallel {
    $pin = $_.Pin
    $from = $_.From
    $target = $_.Target
    $staging = "$target.seeding-$PID-$([guid]::NewGuid().ToString('N').Substring(0, 8))"
    try {
        # --local shares the other clone's object files as hard links; git never changes one. The
        # checkout writes the files from those objects, so an edit made over there does not come along.
        $log = git clone -q --local --no-checkout -c core.fsmonitor=false $from $staging 2>&1
        if ($LASTEXITCODE -eq 0) { $log = git -C $staging checkout -q --detach $pin.Commit 2>&1 }
        if ($LASTEXITCODE -eq 0) { $log = git -C $staging remote set-url origin $pin.Url 2>&1 }
        if ($LASTEXITCODE -eq 0 -and -not (Test-Path -LiteralPath "$staging/.gitmodules")) {
            [System.IO.File]::WriteAllText("$staging/.git/olo-pin", $pin.Commit)
            try {
                [System.IO.Directory]::Move($staging, $target)
                $pin.Name
            }
            catch {
                # Another concurrent configure (e.g. dev-cached vs clangcl) published first;
                # keep the published directory and discard only our own staging directory.
                if (-not (Test-Path -LiteralPath $target)) {
                    Write-Host "-- fetched sources: $($pin.Name) could not be published to ${target}: $($_.Exception.GetBaseException().Message)"
                }
            }
        }
        elseif ($log) {
            Write-Host "-- fetched sources: $($pin.Name) could not be taken from ${from}: $log"
        }
    }
    finally {
        if (Test-Path -LiteralPath $staging) {
            Remove-Item -LiteralPath $staging -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
})
Write-Host ('-- fetched sources: {0} taken from other worktrees in {1:n0} s ({2})' -f
    $taken.Count, $clock.Elapsed.TotalSeconds, (($taken | Sort-Object) -join ', '))
exit 0
